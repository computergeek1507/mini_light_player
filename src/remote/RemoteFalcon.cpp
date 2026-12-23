// First, because on Windows it has to pull in winsock2.h before anything else
// gets the chance to include windows.h.
#include <httplib.h>

#include "RemoteFalcon.h"

#include "../config.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <random>

using nlohmann::json;
using namespace std::chrono_literals;

namespace
{
	// How long before the end of a sequence the next one is asked for. Later
	// means more time to vote, but the answer has to make it back in time.
	constexpr uint64_t kFetchAheadMS = 4000;

	// Calls that can wait are kept away from the end of a sequence, so a slow
	// answer to one cannot make the fetch miss it.
	constexpr uint64_t kQuietMS = 15000;

	// These are the intervals the FPP plugin uses.
	constexpr auto kHeartbeatEvery = 30s;
	constexpr auto kModeRetry = 30s;
	constexpr auto kModeRefresh = 300s;
	constexpr auto kInterruptPoll = 2s;
	constexpr auto kSyncCheck = 20s;

	std::string Text(json const& doc, char const* key)
	{
		if (!doc.is_object())
		{
			return {};
		}
		auto const found = doc.find(key);
		return found != doc.end() && found->is_string() ? found->get<std::string>() : std::string();
	}
}

struct RemoteFalcon::Connection
{
	// Held for everything that involves TLS, see CMakeLists.txt.
	static inline std::mutex TlsMutex;

	~Connection()
	{
		std::lock_guard const lock(TlsMutex);
		Client.reset();
	}

	explicit Connection(RemoteFalconSettings const& settings)
	{
		std::lock_guard const lock(TlsMutex);

		// "https://host/path" into what the client wants and the path to put
		// in front of every call.
		auto const scheme = settings.Url.find("://");
		auto const slash = settings.Url.find('/', scheme == std::string::npos ? 0 : scheme + 3);
		Client = std::make_unique<httplib::Client>(settings.Url.substr(0, slash));
		Prefix = slash == std::string::npos ? std::string() : settings.Url.substr(slash);
		while (Prefix.ends_with('/'))
		{
			Prefix.pop_back();
		}
		Client->set_connection_timeout(5s);
		Client->set_read_timeout(8s);
		Client->set_write_timeout(5s);
		Client->set_keep_alive(true);
		Client->set_default_headers({
			{ "remotetoken", settings.Token },
			{ "Accept", "application/json" },
			{ "User-Agent", std::string("mini_light_player/") + PROJECT_VER },
		});
	}

	Reply Send(std::string const& method, std::string const& path, json const* body)
	{
		std::lock_guard const lock(TlsMutex);
		std::string const target = Prefix + path;
		std::string const text = body != nullptr ? body->dump(-1, ' ', false, json::error_handler_t::replace) : std::string();
		auto const result = method == "GET" ? Client->Get(target) : Client->Post(target, text, "application/json");
		if (!result)
		{
			Error = httplib::to_string(result.error());
			return {};
		}
		RetryAfter = result->get_header_value("Retry-After");
		return { result->status, result->body };
	}

	std::unique_ptr<httplib::Client> Client;
	std::string Prefix;
	std::string Error;
	std::string RetryAfter;
};

RemoteFalcon::RemoteFalcon(Hooks hooks) :
	m_hooks(std::move(hooks)), m_logger(spdlog::get("miniplayer"))
{
}

RemoteFalcon::~RemoteFalcon()
{
	Stop();
}

void RemoteFalcon::Stop()
{
	m_stop = true;
	{
		// Cuts off a call in progress rather than waiting for its timeout.
		std::lock_guard const lock(m_connectionMutex);
		if (m_connection)
		{
			m_connection->Client->stop();
		}
	}
	if (m_thread.joinable())
	{
		m_thread.join();
	}
	m_stop = false;
}

void RemoteFalcon::Configure(RemoteFalconSettings const& settings)
{
	std::lock_guard const lock(m_configureMutex);
	if (settings == m_settings)
	{
		return;
	}

	Stop();
	m_settings = settings;
	SetStatus({}, false);
	if (!settings.Enabled)
	{
		return;
	}
	// Nothing leaves this machine until there is a token.
	if (settings.Token.empty())
	{
		SetStatus("Enter the show token from your Remote Falcon account.", false);
		return;
	}
	SetStatus("Connecting", false);
	m_thread = std::thread(&RemoteFalcon::Run, this, settings);
}

std::string RemoteFalcon::GetStatus() const
{
	std::lock_guard const lock(m_statusMutex);
	return m_status;
}

bool RemoteFalcon::IsHealthy() const
{
	std::lock_guard const lock(m_statusMutex);
	return m_healthy;
}

void RemoteFalcon::SetStatus(std::string text, bool healthy)
{
	std::lock_guard const lock(m_statusMutex);
	if (!text.empty() && text != m_status)
	{
		m_logger->info("Remote Falcon: {}", text);
	}
	m_status = std::move(text);
	m_healthy = healthy;
}

json RemoteFalcon::SyncBody(std::string const& playlist) const
{
	json entries = json::array();
	int position = 0;
	for (auto const& entry : m_hooks.Entries(playlist))
	{
		entries.push_back({
			{ "playlistName", entry.Name },
			{ "playlistDuration", entry.Seconds },
			{ "playlistIndex", ++position },
			{ "playlistType", "SEQUENCE" },
		});
	}
	return { { "playlists", entries } };
}

std::string RemoteFalcon::Hash(RemoteFalconSettings const& settings, json const& body)
{
	// FNV-1a: only has to notice a change, and to stay the same between builds.
	uint64_t hash = 14695981039346656037ULL;
	std::string const text = settings.Url + '\n' + settings.Token + '\n' + settings.Playlist + '\n' +
		body.dump(-1, ' ', false, json::error_handler_t::replace);
	for (unsigned char const c : text)
	{
		hash = (hash ^ c) * 1099511628211ULL;
	}
	char result[17];
	std::snprintf(result, sizeof(result), "%016llx", static_cast<unsigned long long>(hash));
	return result;
}

std::string RemoteFalcon::Sync(RemoteFalconSettings const& settings)
{
	if (settings.Token.empty())
	{
		return "Enter the show token first.";
	}
	json const body = SyncBody(settings.Playlist);
	if (body.at("playlists").empty())
	{
		return "Choose a playlist with sequences in it first.";
	}

	Connection connection(settings);
	Reply const reply = connection.Send("POST", "/syncPlaylists", &body);
	if (reply.Status == 0)
	{
		return "Cannot reach Remote Falcon: " + connection.Error;
	}
	if (reply.Status == 401 || reply.Status == 404)
	{
		return "Remote Falcon does not know this show token.";
	}
	if (reply.Status < 200 || reply.Status >= 300)
	{
		std::string const reason = Text(json::parse(reply.Body, nullptr, false), "message");
		return "Remote Falcon refused the playlist: " + (reason.empty() ? "error " + std::to_string(reply.Status) : reason);
	}
	m_logger->info("Synced {} sequences to Remote Falcon", body.at("playlists").size());
	m_hooks.SaveSynced(Hash(settings, body));
	return {};
}

RemoteFalcon::Reply RemoteFalcon::Call(char const* method, std::string const& path, json const* body, bool counts)
{
	auto connection = [this]
		{
			std::lock_guard const lock(m_connectionMutex);
			return m_connection;
		}();
	if (m_stop)
	{
		return {};
	}
	Reply const reply = connection->Send(method, path, body);
	if (m_stop)
	{
		return {};
	}

	// Heartbeats keep their own pace and say nothing about the rest.
	if (!counts)
	{
		return reply;
	}

	bool const failed = reply.Status == 0 || reply.Status == 429 || reply.Status >= 500;
	if (!failed)
	{
		m_failures = 0;
		m_pausedUntil = {};
		if (reply.Status == 401 || reply.Status == 404)
		{
			SetStatus("Remote Falcon does not know this show token.", false);
			m_pausedUntil = Clock::now() + 60s;
		}
		return reply;
	}

	// Waits longer each time, and at random, so that not every show in the
	// country comes back in the same second after an outage.
	static thread_local std::mt19937 random{ std::random_device{}() };
	double const limit = std::min(30.0, static_cast<double>(1 << std::min(m_failures, 5)));
	double seconds = 0.5 + std::uniform_real_distribution<double>(0.0, limit)(random);
	if (int const asked = std::atoi(connection->RetryAfter.c_str()); reply.Status != 0 && asked > 0)
	{
		seconds = std::max(seconds, std::min(120.0, static_cast<double>(asked)));
	}
	++m_failures;
	m_pausedUntil = Clock::now() + std::chrono::milliseconds(static_cast<int64_t>(seconds * 1000));
	m_logger->debug("Remote Falcon {} failed: {}", path, reply.Status == 0 ? connection->Error : std::to_string(reply.Status));
	if (m_failures >= 2)
	{
		SetStatus(reply.Status == 0 ? "Cannot reach Remote Falcon (" + connection->Error + "). Trying again, the show goes on without it."
			: "Remote Falcon has a problem (error " + std::to_string(reply.Status) + "). Trying again, the show goes on without it.", false);
	}
	return reply;
}

void RemoteFalcon::Run(RemoteFalconSettings settings)
{
	{
		std::lock_guard const lock(m_connectionMutex);
		m_connection = std::make_shared<Connection>(settings);
	}
	m_active = settings;
	m_voting = false;
	m_modeKnown = false;
	m_emptySinceMode = false;
	m_nextMode = m_nextHeartbeat = m_nextPoll = {};
	m_nextSyncCheck = Clock::now() + kSyncCheck;
	m_pendingHash.clear();
	m_sentPlaying.reset();
	m_sentNext.reset();
	m_sentControl.reset();
	m_failures = 0;
	m_pausedUntil = {};

	while (!m_stop)
	{
		ShowState const state = m_hooks.State();
		auto const now = Clock::now();
		bool const quiet = !state.Active || state.RemainingMS > kQuietMS;
		bool const ready = now >= m_pausedUntil;

		// The one that matters most, so it goes first.
		if (ready && m_modeKnown && state.Playing && state.TakesRequests)
		{
			if (settings.Interrupt && !state.FromViewer)
			{
				if (now >= m_nextPoll)
				{
					m_nextPoll = now + kInterruptPoll;
					FetchRequest(true);
					continue;
				}
			}
			else if (state.RemainingMS <= kFetchAheadMS && m_fetchedFor != state.PlayId)
			{
				m_fetchedFor = state.PlayId;
				FetchRequest(false);
				continue;
			}
		}

		if (ready && !m_modeKnown && now >= m_nextMode)
		{
			ReadMode();
		}
		else if (ready && m_modeKnown && m_emptySinceMode && quiet && now >= m_nextMode)
		{
			ReadMode();
		}
		else if (ready && m_modeKnown)
		{
			UpdateShow(state);
			if (settings.ControlWithShow)
			{
				UpdateViewerControl(state);
			}
			if (quiet && now >= m_nextSyncCheck)
			{
				m_nextSyncCheck = now + kSyncCheck;
				SyncIfChanged();
			}
		}
		if (quiet && now >= m_nextHeartbeat)
		{
			m_nextHeartbeat = now + kHeartbeatEvery;
			Heartbeat();
		}

		for (int i = 0; i < 5 && !m_stop; ++i)
		{
			std::this_thread::sleep_for(50ms);
		}
	}

	std::lock_guard const lock(m_connectionMutex);
	m_connection.reset();
}

void RemoteFalcon::ReadMode()
{
	m_nextMode = Clock::now() + (m_modeKnown ? std::chrono::seconds(kModeRefresh) : std::chrono::seconds(kModeRetry));
	Reply const reply = Call("GET", "/remotePreferences");
	std::string mode = Text(json::parse(reply.Body, nullptr, false), "viewerControlMode");
	std::transform(mode.begin(), mode.end(), mode.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	if (reply.Status != 200 || (mode != "voting" && mode != "jukebox"))
	{
		// An outage is retried at the pace set by Call().
		if (!m_modeKnown && (reply.Status == 0 || reply.Status == 429 || reply.Status >= 500))
		{
			m_nextMode = {};
		}
		else if (reply.Status == 200)
		{
			SetStatus("Remote Falcon did not say how viewers choose. Check the settings there.", false);
		}
		return;
	}
	m_voting = mode == "voting";
	m_modeKnown = true;
	m_emptySinceMode = false;
	m_nextMode = Clock::now() + kModeRefresh;
	SetStatus(m_voting ? "Connected, viewers vote for the next sequence" : "Connected, viewers request sequences", true);
}

void RemoteFalcon::FetchRequest(bool now)
{
	// This takes it off the queue there, so it is never sent twice.
	Reply const reply = Call("GET", m_voting ? "/highestVotedPlaylist" : "/nextPlaylistInQueue?updateQueue=true");
	m_lastFetch = static_cast<int64_t>(std::time(nullptr));
	if (reply.Status < 200 || reply.Status >= 300)
	{
		return;
	}

	json const answer = json::parse(reply.Body, nullptr, false);
	std::string const name = Text(answer, m_voting ? "winningPlaylist" : "nextPlaylist");
	if (name.empty())
	{
		m_emptySinceMode = true;
		return;
	}
	auto const position = answer.find("playlistIndex");
	bool const accepted = m_hooks.Play(name, position != answer.end() && position->is_number_integer() ? position->get<int>() : -1, now);
	if (accepted)
	{
		m_logger->info("Remote Falcon: {} {} {}", m_voting ? "viewers voted for" : "a viewer requested", name, now ? "(now)" : "(next)");
	}
	else
	{
		m_logger->warn("Remote Falcon: cannot play {}, which is not in the playlist any more or came after the show was stopped", name);
	}
}

void RemoteFalcon::UpdateShow(ShowState const& state)
{
	// Nothing is wrong between two sequences, there is just nothing to tell.
	if (state.Active && !state.Playing)
	{
		return;
	}

	std::string const playing = state.Active ? state.Sequence : std::string();
	if (m_sentPlaying != playing)
	{
		json const body{ { "playlist", playing } };
		if (Call("POST", "/updateWhatsPlaying", &body).Status != 200)
		{
			return;
		}
		m_sentPlaying = playing;
		if (playing.empty())
		{
			m_sentNext = std::string(); // cleared along with it
		}
	}
	// An empty one would clear what is playing as well.
	if (!playing.empty() && !state.Next.empty() && m_sentNext != state.Next)
	{
		json const body{ { "sequence", state.Next } };
		if (Call("POST", "/updateNextScheduledSequence", &body).Status == 200)
		{
			m_sentNext = state.Next;
		}
	}
	if (m_failures == 0 && !IsHealthy())
	{
		SetStatus(m_voting ? "Connected, viewers vote for the next sequence" : "Connected, viewers request sequences", true);
	}
}

void RemoteFalcon::UpdateViewerControl(ShowState const& state)
{
	bool const open = state.Active && state.Scheduled;
	if (m_sentControl == open)
	{
		return;
	}
	json const body{ { "viewerControlEnabled", open ? "Y" : "N" } };
	if (Call("POST", "/updateViewerControl", &body).Status == 200)
	{
		m_sentControl = open;
		m_logger->info("Remote Falcon: viewer control {}", open ? "on" : "off");
	}
}

void RemoteFalcon::Heartbeat()
{
	json body{
		{ "pluginVersion", std::string("mini_light_player ") + PROJECT_VER },
		{ "viewerControlMode", m_voting ? "voting" : "jukebox" },
		{ "modeConfirmed", m_modeKnown },
		{ "lastControlFetchAt", nullptr },
	};
	if (m_lastFetch)
	{
		body["lastControlFetchAt"] = *m_lastFetch;
	}
	Call("POST", "/fppHeartbeat", &body, false);
}

void RemoteFalcon::SyncIfChanged()
{
	// Only once the user has synced this playlist by hand. A sync takes every
	// sequence that is not in it out of the show, which must not come as a
	// surprise to someone who only just entered their token.
	if (m_active.Synced.empty())
	{
		return;
	}
	json const body = SyncBody(m_active.Playlist);
	std::string const hash = Hash(m_active, body);
	if (body.at("playlists").empty() || hash == m_active.Synced)
	{
		m_pendingHash.clear();
		return;
	}
	// Has to look the same twice in a row, so editing is over.
	if (hash != m_pendingHash)
	{
		m_pendingHash = hash;
		return;
	}
	Reply const reply = Call("POST", "/syncPlaylists", &body);
	if (reply.Status >= 200 && reply.Status < 300)
	{
		m_logger->info("Synced the changed playlist to Remote Falcon");
		m_active.Synced = hash;
		m_hooks.SaveSynced(hash);
	}
	else if (reply.Status == 400)
	{
		m_logger->warn("Remote Falcon refused the changed playlist: {}", Text(json::parse(reply.Body, nullptr, false), "message"));
		m_active.Synced = hash; // asking again would not help
	}
}
