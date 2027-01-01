#include "WebServerImpl.h"

#include "NetInfo.h"
#include "SystemClock.h"

#include "../config.h"
#include "../outputs/SerialSender.h"
#include "../players/PlayListManager.h"
#include "../players/SequencePlayer.h"

#include "WebIndex.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <array>
#include <ctime>
#include <fstream>
#include <limits>
#include <random>
#include <stdexcept>

using nlohmann::json;
namespace fs = std::filesystem;
using namespace Web;

namespace
{
	constexpr char const* kSettingsFile = "player_settings.json";

	// Everything except an upload is a few kilobytes of JSON.
	constexpr uint64_t kMaxJsonBody = 4 * 1024 * 1024;

	// Left free on the disk, so a big upload cannot fill the SD card the
	// operating system is running from.
	constexpr uint64_t kReservedSpace = 100ULL * 1024 * 1024;

	// The loader falls back to defaults for anything malformed, which is right
	// for a file edited by hand but would hide mistakes made here.
	std::vector<Schedule> ReadSchedules(json const& body, PlayListManager const& playlists)
	{
		std::vector<Schedule> schedules;
		for (auto const& entry : body)
		{
			std::string const name = entry.at("playList").get<std::string>();
			Require(playlists.GetPlayList(name).has_value(), "There is no playlist called " + name + ".");

			auto const noTime = std::chrono::milliseconds{ -1 };
			auto const badDate = std::chrono::year_month_day{};
			auto const start = ScheduleJson::ParseTime(entry.at("startTime").get<std::string>(), noTime);
			auto const end = ScheduleJson::ParseTime(entry.at("endTime").get<std::string>(), noTime);
			auto const from = ScheduleJson::ParseDate(entry.at("startDate").get<std::string>(), badDate);
			auto const until = ScheduleJson::ParseDate(entry.at("endDate").get<std::string>(), badDate);

			auto const day = std::chrono::hours{ 24 };
			Require(start >= start.zero() && start < day && end >= end.zero() && end <= day,
				"Enter a start and an end time.");
			Require(start != end, "The start and end times are the same.");
			Require(from.ok() && until.ok(), "Enter a first and a last date.");
			Require(std::chrono::sys_days{ from } <= std::chrono::sys_days{ until },
				"The last date is before the first date.");

			auto const days = entry.at("days").get<std::vector<std::string>>();
			for (auto const& name : days)
			{
				static std::array<std::string, 7> const known{ "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };
				Require(std::find(known.begin(), known.end(), name) != known.end(), "Unknown day: " + name);
			}
			schedules.push_back(entry.get<Schedule>());
		}
		return schedules;
	}

	// A sequence's name the way people know it.
	std::string Stem(std::string const& path)
	{
		auto const slash = path.find_last_of("/\\");
		std::string const name = slash == std::string::npos ? path : path.substr(slash + 1);
		return name.substr(0, name.find_last_of('.'));
	}

	std::string LocalClock(char const* format)
	{
		std::time_t const now = std::time(nullptr);
		std::tm local{};
#ifdef _WIN32
		localtime_s(&local, &now);
#else
		localtime_r(&now, &local);
#endif
		char text[32]{};
		std::strftime(text, sizeof(text), format, &local);
		return text;
	}

	std::string DayAndTime(NextStart const& next)
	{
		return Schedule::DayName(next.Date) + " " + ScheduleJson::FormatTime(next.Time).substr(0, 5);
	}

	json OledToJson(OledSettings const& oled)
	{
		return { { "panel", oled.Panel }, { "bus", oled.Bus }, { "address", oled.Address }, { "flip", oled.Flip } };
	}

	OledSettings OledFromJson(json const& doc, OledSettings oled)
	{
		oled.Panel = doc.value("panel", oled.Panel);
		oled.Bus = doc.value("bus", oled.Bus);
		oled.Address = std::clamp(doc.value("address", oled.Address), 0x03, 0x77);
		oled.Flip = doc.value("flip", oled.Flip);

		auto const panels = OledDisplay::Panels();
		if (std::find(panels.begin(), panels.end(), oled.Panel) == panels.end())
		{
			oled.Panel.clear();
		}
		// It gets opened and written to, so nothing but an I2C bus will do.
		if (!oled.Bus.starts_with("/dev/i2c-") || oled.Bus.find('/', 5) != std::string::npos)
		{
			oled.Bus = OledSettings{}.Bus;
		}
		return oled;
	}

	json ColorlightToJson(ColorlightSettings const& panels)
	{
		return { { "interface", panels.Interface }, { "width", panels.Width }, { "height", panels.Height },
			{ "startChannel", panels.StartChannel }, { "order", panels.Order },
			{ "brightness", panels.Brightness }, { "gamma", panels.Gamma } };
	}

	// Throws if they make no sense.
	ColorlightSettings ColorlightFromJson(json const& doc, ColorlightSettings panels)
	{
		panels.Interface = doc.value("interface", panels.Interface);
		panels.Width = doc.value("width", panels.Width);
		panels.Height = doc.value("height", panels.Height);
		int64_t const start = doc.value("startChannel", static_cast<int64_t>(panels.StartChannel));
		panels.Order = doc.value("order", panels.Order);
		panels.Brightness = std::clamp(doc.value("brightness", panels.Brightness), 0, 100);
		panels.Gamma = std::clamp(doc.value("gamma", panels.Gamma), 0.1, 5.0);

		Require(panels.Width >= 1 && panels.Width <= 4096 && panels.Height >= 1 && panels.Height <= 4096,
			"The width and height of the panels must be between 1 and 4096 pixels.");
		// The player holds this many channels.
		constexpr int64_t limit = 8192 * 1024;
		Require(start >= 1 && start <= limit && static_cast<int64_t>(panels.Channels()) <= limit - (start - 1),
			"The panels do not fit in the channels this player can use. Check the start channel and the size.");
		panels.StartChannel = static_cast<uint64_t>(start);

		std::string sorted = panels.Order;
		std::sort(sorted.begin(), sorted.end());
		Require(sorted == "BGR", "The color order must be made of R, G and B.");
		return panels;
	}

	std::string NewUuid()
	{
		std::random_device random;
		char text[40];
		std::snprintf(text, sizeof(text), "%08x-%04x-4%03x-%04x-%04x%08x", random(), random() & 0xFFFF,
			random() & 0xFFF, 0x8000 | (random() & 0x3FFF), random() & 0xFFFF, random());
		return text;
	}
}

void Web::Send(httplib::Response& res, json const& body, int status)
{
	res.status = status;
	res.set_content(Dump(body, -1), "application/json");
}

std::string Web::Dump(json const& doc, int indent)
{
	// File names on disk are not guaranteed to be valid UTF-8.
	return doc.dump(indent, ' ', false, json::error_handler_t::replace);
}

void Web::Require(bool ok, std::string message, int status)
{
	if (!ok)
	{
		throw ApiError{ status, std::move(message) };
	}
}

httplib::Server::Handler Web::Guarded(httplib::Server::Handler handler)
{
	return [handler = std::move(handler)](httplib::Request const& req, httplib::Response& res)
	{
		try
		{
			handler(req, res);
		}
		catch (ApiError const& error)
		{
			Send(res, { { "error", error.Message } }, error.Status);
		}
		catch (json::exception const&)
		{
			Send(res, { { "error", "The request was not understood." } }, 400);
		}
		catch (std::exception const& ex)
		{
			Send(res, { { "error", ex.what() } }, 500);
		}
	};
}

bool Web::WriteFile(fs::path const& target, std::string const& content, bool ownerOnly)
{
	fs::path temporary = target;
	temporary += ".tmp";
	{
		std::ofstream output(temporary, std::ios::trunc);
		output << content << std::endl;
		output.close();
		if (!output)
		{
			return false;
		}
	}
	std::error_code ec;
	if (ownerOnly)
	{
		fs::permissions(temporary, fs::perms::owner_read | fs::perms::owner_write, ec);
	}
	fs::rename(temporary, target, ec);
	return !ec;
}

WebServer::WebServer(SequencePlayer& player, PlayListManager& playlists, std::mutex& mutex,
	std::string showFolder, bool forceMultisync) :
	m_player(player), m_playlists(playlists), m_mutex(mutex), m_showFolder(std::move(showFolder)),
	m_forceMultisync(forceMultisync), m_files(fs::path(m_showFolder)),
	m_follower(player, mutex, [this](std::string const& name)
		{
			for (auto const& file : m_files.List())
			{
				if (file.Kind == FileKind::Sequence && file.Name == name)
				{
					return (m_files.Root() / fs::path(file.Path)).string();
				}
			}
			return std::string();
		}),
	m_oled([this] { return GetOledContent(); }), m_remote(MakeRemoteHooks()), m_impl(std::make_unique<Impl>()),
	m_logger(spdlog::get("miniplayer"))
{
	LoadSettings();
	m_identity.HostName = NetInfo::HostName();
	m_identity.Model = HardwareModel();
	if (m_settings.Uuid.empty())
	{
		m_settings.Uuid = NewUuid();
		if (!SaveSettings())
		{
			m_logger->warn("Could not write to the show folder");
		}
	}
	m_identity.Uuid = m_settings.Uuid;
	ApplySettings();
	AddRoutes();
	AddFileRoutes();
	AddPlaybackRoutes();
	AddFppRoutes();
	AddRemoteRoutes();
	AddClockRoute();
	AddNetworkRoutes();
}

WebServer::~WebServer()
{
	if (m_thread.joinable())
	{
		m_impl->Server.wait_until_ready();
		m_impl->Server.stop();
		m_thread.join();
	}
}

void WebServer::Start(int port, int lastPort)
{
	auto& server = m_impl->Server;

	server.set_payload_max_length(std::numeric_limits<size_t>::max());
	server.set_read_timeout(30, 0);
	server.set_write_timeout(30, 0);
	// So stopping the player never waits long on an idle browser tab.
	server.set_keep_alive_timeout(2);

#ifndef _WIN32
	// The library's default lets two players share a port without complaint,
	// each getting some of the requests.
	server.set_socket_options([](socket_t sock)
		{
			int const yes = 1;
			setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
		});
#endif

	int const wanted = port;
	while (!server.bind_to_port("0.0.0.0", port))
	{
		if (port < lastPort)
		{
			// Without this the library refuses to try again.
			server.stop();
			++port;
			continue;
		}
		throw std::runtime_error("cannot open port " + std::to_string(wanted) +
			" for the web interface. Another program may be using it, or it needs administrator rights. Pick another one, for example --web=8090");
	}
	m_thread = std::thread([this] { m_impl->Server.listen_after_bind(); });
	if (port != wanted)
	{
		m_logger->warn("Port {} is taken, using {} instead", wanted, port);
	}
	m_logger->info("Web interface on port {}, open http://localhost:{} here", port, port);
	for (auto const& address : NetInfo::LocalAddresses())
	{
		m_logger->info("From a phone: http://{}:{}", address, port);
	}

	m_identity.WebPort = port;
	m_discovery = std::make_unique<FppDiscovery>(m_identity,
		[this](uint8_t const* data, size_t length, std::string const& from, std::chrono::steady_clock::time_point arrival)
		{
			m_follower.OnPacket(data, length, from, arrival);
		});
	m_discovery->SetRemote(m_settings.Follow);
	m_discovery->Start();
	m_oled.Configure(m_settings.Oled);
	m_remote.Configure(ActiveRemote());
}

void WebServer::LoadSettings()
{
	std::ifstream input(fs::path(m_showFolder) / kSettingsFile);
	if (!input.is_open())
	{
		return;
	}
	try
	{
		json const doc = json::parse(input);
		m_settings.AudioDevice = doc.value("audioDevice", std::string());
		m_settings.Volume = std::clamp(doc.value("volume", 100), 0, 100);
		m_settings.Multisync = doc.value("multisync", false);
		// Two of them following each other would go round in circles.
		m_settings.Follow = doc.value("follow", false) && !m_forceMultisync;
		m_settings.Uuid = doc.value("uuid", std::string());
		m_settings.TimeZone = doc.value("timeZone", std::string());
		if (SystemClock::IsKnownZone(m_settings.TimeZone))
		{
			SystemClock::UseZone(m_settings.TimeZone);
		}
		else
		{
			m_settings.TimeZone.clear();
		}
		m_settings.SerialPorts = doc.value("serialPorts", std::map<std::string, std::string>{});
		m_settings.Oled = OledFromJson(doc.value("oled", json::object()), {});
		json const remote = doc.value("remoteFalcon", json::object());
		m_settings.Remote = RemoteFromJson(remote, {});
		m_settings.Remote.Synced = remote.value("synced", std::string());
		m_settings.Colorlight = ColorlightFromJson(doc.value("colorlight", json::object()), {});
	}
	catch (json::exception const& ex)
	{
		m_logger->warn("Ignoring {}: {}", kSettingsFile, ex.what());
	}
	catch (ApiError const& error)
	{
		m_logger->warn("Ignoring part of {}: {}", kSettingsFile, error.Message);
	}
}

bool WebServer::SaveSettings() const
{
	return WriteFile(fs::path(m_showFolder) / kSettingsFile, Dump({
		{ "audioDevice", m_settings.AudioDevice },
		{ "volume", m_settings.Volume },
		{ "multisync", m_settings.Multisync },
		{ "follow", m_settings.Follow },
		{ "uuid", m_settings.Uuid },
		{ "timeZone", m_settings.TimeZone },
		{ "serialPorts", m_settings.SerialPorts },
		{ "colorlight", ColorlightToJson(m_settings.Colorlight) },
		{ "oled", OledToJson(m_settings.Oled) },
		{ "remoteFalcon", {
			{ "enabled", m_settings.Remote.Enabled },
			{ "token", m_settings.Remote.Token },
			{ "url", m_settings.Remote.Url },
			{ "playlist", m_settings.Remote.Playlist },
			{ "interrupt", m_settings.Remote.Interrupt },
			{ "controlWithShow", m_settings.Remote.ControlWithShow },
			{ "synced", m_settings.Remote.Synced },
		} },
	}), true); // it holds the show token
}

void WebServer::ApplySettings()
{
	m_player.Audio().SetDevice(m_settings.AudioDevice);
	m_player.Audio().SetVolume(m_settings.Volume);
	m_player.SetMultisync((m_settings.Multisync || m_forceMultisync) && !m_settings.Follow);
	m_playlists.SetSuspended(m_settings.Follow);
	m_follower.SetEnabled(m_settings.Follow);
	m_player.SetSerialPorts(m_settings.SerialPorts);
	m_player.SetColorlight(m_settings.Colorlight);
}

OledContent WebServer::GetOledContent()
{
	OledContent content;
	auto const addresses = NetInfo::LocalAddresses();
	content.Address = addresses.empty() ? "No network" : addresses.front();
	if (m_identity.WebPort != 80 && !addresses.empty())
	{
		content.Address += ":" + std::to_string(m_identity.WebPort);
	}

	std::lock_guard const lock(m_mutex);
	content.Clock = LocalClock("%H:%M");
	content.Playing = m_player.IsPlaying();
	if (m_settings.Follow && !content.Playing && m_player.GetLastError().empty())
	{
		content.Title = "Remote";
		content.Detail = "Waiting for the player";
	}
	else if (content.Playing)
	{
		content.Title = fs::path(m_player.GetSequenceName()).stem().string();
		content.Detail = m_settings.Follow ? "Following " + m_follower.GetMaster() : m_playlists.IsQueuedPlaying() ? "Viewer request" : m_playlists.GetPlayingName();
		content.ElapsedMS = static_cast<uint64_t>(m_player.GetCurrentFrame()) * m_player.GetStepTimeMS();
		content.DurationMS = m_player.GetDurationMS();
	}
	else if (!m_player.GetLastError().empty())
	{
		content.Title = "Problem";
		content.Detail = m_player.GetLastError();
	}
	else if (auto const next = m_playlists.GetNextStart(); next)
	{
		content.Title = next->PlayListName;
		content.Detail = "Starts " + DayAndTime(*next);
	}
	else
	{
		content.Title = "Ready";
		content.Detail = "Nothing scheduled";
	}
	return content;
}

std::string WebServer::SaveShow()
{
	return m_playlists.SavePlayLists(m_showFolder)
		? std::string()
		: "Could not write to the show folder. The change works until the player restarts.";
}

RemoteFalcon::Hooks WebServer::MakeRemoteHooks()
{
	RemoteFalcon::Hooks hooks;
	hooks.State = [this]
		{
			std::lock_guard const lock(m_mutex);
			RemoteFalcon::ShowState state;
			state.Playing = m_player.IsPlaying();
			state.Active = state.Playing || m_playlists.GetMode() != PlayMode::Idle;
			state.Scheduled = m_playlists.GetMode() == PlayMode::Schedule;
			// Not for a single sequence that is being tried out.
			state.TakesRequests = m_playlists.GetMode() != PlayMode::Idle && !m_playlists.GetPlayingName().empty();
			state.FromViewer = m_playlists.IsQueuedPlaying();
			state.PlayId = m_playlists.GetPlayId();
			state.Next = Stem(m_playlists.GetNextSequence());
			if (state.Playing)
			{
				state.Sequence = Stem(m_player.GetSequenceName());
				uint64_t const elapsed = static_cast<uint64_t>(m_player.GetCurrentFrame()) * m_player.GetStepTimeMS();
				state.RemainingMS = m_player.GetDurationMS() - std::min<uint64_t>(elapsed, m_player.GetDurationMS());
			}
			return state;
		};
	hooks.Entries = [this](std::string const& name)
		{
			std::vector<PlayListItem> items;
			{
				std::lock_guard const lock(m_mutex);
				if (auto const playlist = m_playlists.GetPlayList(name); playlist)
				{
					items = playlist->get().PlayListItems;
				}
			}
			auto const files = m_files.List();
			std::vector<RemoteFalcon::Entry> entries;
			for (auto const& item : items)
			{
				std::string const file = Stem(item.SequenceFile);
				auto const found = std::find_if(files.begin(), files.end(), [&](ShowFile const& candidate)
					{ return candidate.Kind == FileKind::Sequence && Stem(candidate.Name) == file; });
				entries.push_back({ file, found == files.end() ? 0 : found->DurationMS / 1000 });
			}
			return entries;
		};
	hooks.Play = [this](std::string const& name, int position, bool now)
		{
			std::lock_guard const lock(m_mutex);
			auto const playlist = m_playlists.GetPlayList(m_settings.Remote.Playlist);
			if (!playlist)
			{
				return false;
			}
			auto const& items = playlist->get().PlayListItems;
			auto const same = [&](PlayListItem const& item) { return Stem(item.SequenceFile) == name; };
			// The position tells two entries of the same sequence apart. The
			// name decides, as the playlist may have changed since the sync.
			auto found = std::find_if(items.begin(), items.end(), same);
			if (position >= 1 && static_cast<size_t>(position) <= items.size() && same(items.at(position - 1)))
			{
				found = items.begin() + (position - 1);
			}
			if (found == items.end() || !m_playlists.QueueNext(*found))
			{
				return false;
			}
			if (now)
			{
				m_player.StopSequence();
			}
			return true;
		};
	hooks.SaveSynced = [this](std::string const& hash)
		{
			std::lock_guard const lock(m_mutex);
			m_settings.Remote.Synced = hash;
			SaveSettings();
		};
	return hooks;
}

RemoteFalconSettings WebServer::ActiveRemote() const
{
	RemoteFalconSettings remote = m_settings.Remote;
	remote.Enabled = remote.Enabled && !m_settings.Follow;
	return remote;
}

json WebServer::RemoteToJson() const
{
	RemoteFalconSettings const& remote = m_settings.Remote;
	return {
		{ "enabled", remote.Enabled },
		// Not the token itself: it gives control over the show on their site.
		{ "hasToken", !remote.Token.empty() },
		{ "url", remote.Url },
		{ "defaultUrl", RemoteFalconSettings::kDefaultUrl },
		{ "playlist", remote.Playlist },
		{ "interrupt", remote.Interrupt },
		{ "controlWithShow", remote.ControlWithShow },
		{ "synced", !remote.Synced.empty() },
	};
}

RemoteFalconSettings WebServer::RemoteFromJson(json const& doc, RemoteFalconSettings settings)
{
	RemoteFalconSettings const before = settings;
	settings.Url = doc.value("url", settings.Url);
	if (settings.Url.empty())
	{
		settings.Url = RemoteFalconSettings::kDefaultUrl;
	}
	bool const printable = std::none_of(settings.Url.begin(), settings.Url.end(),
		[](unsigned char c) { return c <= 0x20 || c >= 0x7F; });
	Require(printable && (settings.Url.starts_with("https://") || settings.Url.starts_with("http://")),
		"The Remote Falcon address has to start with https://");
	// Otherwise anyone on the network could have the saved token sent to them
	// by changing the address.
	if (settings.Url != before.Url)
	{
		settings.Token.clear();
	}

	settings.Token = doc.value("token", settings.Token);
	std::erase_if(settings.Token, [](unsigned char c) { return c <= 0x20 || c >= 0x7F; });
	settings.Playlist = doc.value("playlist", settings.Playlist);
	settings.Enabled = doc.value("enabled", settings.Enabled);
	settings.Interrupt = doc.value("interrupt", settings.Interrupt);
	settings.ControlWithShow = doc.value("controlWithShow", settings.ControlWithShow);
	if (settings.Url != before.Url || settings.Token != before.Token || settings.Playlist != before.Playlist)
	{
		settings.Synced.clear();
	}
	return settings;
}

json WebServer::Status() const
{
	bool const playing = m_player.IsPlaying();
	PlayMode const mode = m_playlists.GetMode();

	json status{
		{ "version", PROJECT_VER },
		{ "time", LocalClock("%Y-%m-%dT%H:%M:%S") },
		{ "canSetClock", SystemClock::IsSupported() },
		{ "playing", playing },
		{ "mode", m_settings.Follow ? "remote" : mode == PlayMode::Manual ? "manual" : mode == PlayMode::Schedule ? "schedule" : "idle" },
		{ "playlist", m_playlists.GetPlayingName() },
		{ "index", m_playlists.GetCurrentIndex() },
		{ "viewer", m_playlists.IsQueuedPlaying() },
		{ "repeat", m_playlists.IsRepeating() },
		{ "held", m_playlists.IsScheduleHeld() },
		{ "message", m_player.GetLastError() },
		{ "outputs", m_player.GetOutputCount() },
		{ "channels", m_player.GetChannelCount() },
		{ "volume", m_settings.Volume },
	};

	if (playing)
	{
		status["sequence"] = m_player.GetSequenceName();
		status["media"] = m_player.IsMusic() ? m_player.GetMediaName() : std::string();
		status["elapsedMs"] = static_cast<uint64_t>(m_player.GetCurrentFrame()) * m_player.GetStepTimeMS();
		status["durationMs"] = m_player.GetDurationMS();
	}
	if (auto const network = m_network.GetProgress(); network.Now != NetworkConfig::State::Idle || !network.Message.empty())
	{
		status["network"] = {
			{ "state", network.Now == NetworkConfig::State::Applying ? "applying"
				: network.Now == NetworkConfig::State::Trial ? "trial"
				: network.Now == NetworkConfig::State::Undoing ? "undoing" : "idle" },
			{ "interface", network.Interface },
			{ "secondsLeft", network.SecondsLeft },
			{ "message", network.Message },
		};
	}
	if (m_settings.Follow)
	{
		status["master"] = m_follower.GetMaster();
		return status;
	}
	if (m_settings.Remote.Enabled)
	{
		status["remoteFalcon"] = { { "text", m_remote.GetStatus() }, { "ok", m_remote.IsHealthy() } };
	}
	if (auto const active = m_playlists.GetActiveSchedule(); active)
	{
		status["active"] = {
			{ "playList", active->get().PlayListName },
			{ "endTime", ScheduleJson::FormatTime(active->get().EndTime) },
		};
	}
	if (auto const next = m_playlists.GetNextStart(); next)
	{
		status["next"] = {
			{ "playList", next->PlayListName },
			{ "date", ScheduleJson::FormatDate(next->Date) },
			{ "time", ScheduleJson::FormatTime(next->Time) },
		};
	}
	return status;
}

void WebServer::AddRoutes()
{
	auto& server = m_impl->Server;

	server.set_pre_routing_handler([](httplib::Request const& req, httplib::Response& res)
		{
			if (req.method == "GET" || req.method == "HEAD")
			{
				return httplib::Server::HandlerResponse::Unhandled;
			}
			// There is no login, so the thing to stop is some other web page
			// open in the same browser posting commands here. A page from
			// another origin needs permission, which it does not get, for a
			// custom header, for JSON and for any method but POST. FPP Connect
			// always sends one of the latter two.
			bool const json = req.get_header_value("Content-Type").starts_with("application/json");
			if (req.method == "POST" && !json && !req.has_header("X-Mini-Player") && !req.path.starts_with("/api/system/"))
			{
				Send(res, { { "error", "Missing X-Mini-Player header." } }, 403);
				return httplib::Server::HandlerResponse::Handled;
			}
			if (!req.path.starts_with("/api/file") && req.get_header_value_u64("Content-Length") > kMaxJsonBody)
			{
				Send(res, { { "error", "The request is too large." } }, 413);
				return httplib::Server::HandlerResponse::Handled;
			}
			return httplib::Server::HandlerResponse::Unhandled;
		});

	server.Get("/", [](httplib::Request const&, httplib::Response& res)
		{
			res.set_header("Cache-Control", "no-cache");
			res.set_content(reinterpret_cast<char const*>(kWebIndex), sizeof(kWebIndex), "text/html; charset=utf-8");
		});

	server.Get("/api/status", Guarded([this](auto const&, auto& res)
		{
			std::lock_guard const lock(m_mutex);
			Send(res, Status());
		}));

	server.Get("/api/show", Guarded([this](auto const&, auto& res)
		{
			std::lock_guard const lock(m_mutex);
			Send(res, {
				{ "playlists", m_playlists.GetAllPlayLists() },
				{ "schedules", m_playlists.GetSchedules() },
			});
		}));

	server.Post("/api/playlists", Guarded([this](auto const& req, auto& res)
		{
			json const body = json::parse(req.body);
			PlayList playlist = body.get<PlayList>();
			std::string const original = body.value("original", std::string());

			std::lock_guard const lock(m_mutex);
			// Picks up an edit made by hand just before this one, instead of
			// writing over it.
			m_playlists.ReloadIfChanged();
			std::string const problem = m_playlists.PutPlayList(original, std::move(playlist));
			Require(problem.empty(), problem, 409);
			std::string const saved = SaveShow();
			Require(saved.empty(), saved, 500);
			Send(res, json::object());
		}));

	server.Post("/api/playlists/delete", Guarded([this](auto const& req, auto& res)
		{
			std::string const name = json::parse(req.body).at("name").template get<std::string>();

			std::lock_guard const lock(m_mutex);
			m_playlists.ReloadIfChanged();
			std::string const problem = m_playlists.RemovePlayList(name);
			Require(problem.empty(), problem, 409);
			std::string const saved = SaveShow();
			Require(saved.empty(), saved, 500);
			Send(res, json::object());
		}));

	server.Put("/api/schedules", Guarded([this](auto const& req, auto& res)
		{
			json const body = json::parse(req.body);

			std::lock_guard const lock(m_mutex);
			m_playlists.ReloadIfChanged();
			m_playlists.SetSchedules(ReadSchedules(body, m_playlists));
			std::string const saved = SaveShow();
			Require(saved.empty(), saved, 500);
			Send(res, json::object());
		}));

	server.Get("/api/settings", Guarded([this](auto const&, auto& res)
		{
			std::lock_guard const lock(m_mutex);
			std::error_code ec;
			auto const space = fs::space(m_files.Root(), ec);
			Send(res, {
				{ "audioDevice", m_settings.AudioDevice },
				{ "audioDevices", m_player.Audio().ListDevices() },
				{ "volume", m_settings.Volume },
				{ "multisync", m_settings.Multisync || m_forceMultisync },
				{ "multisyncForced", m_forceMultisync },
				{ "follow", m_settings.Follow },
				{ "fppOutputs", m_player.HasFppOutputs() },
				{ "serialOutputs", SerialStatus() },
				{ "serialDevices", SerialSender::ListPorts() },
				{ "colorlight", ColorlightStatus() },
				{ "oledSupported", OledDisplay::IsSupported() },
				{ "oledPanels", OledDisplay::Panels() },
				{ "oledBuses", OledDisplay::Buses() },
				{ "oled", OledToJson(m_settings.Oled) },
				{ "oledError", m_oled.GetError() },
				{ "remoteFalcon", RemoteToJson() },
				{ "clockSynchronised", SystemClock::IsSynchronised() },
				{ "timeZone", m_settings.TimeZone.empty() ? SystemClock::SystemZone() : m_settings.TimeZone },
				{ "showFolder", fs::absolute(m_files.Root(), ec).string() },
				{ "freeBytes", ec ? 0 : static_cast<uint64_t>(space.available) },
			});
		}));

	// Takes any subset of the settings.
	server.Put("/api/settings", Guarded([this](auto const& req, auto& res)
		{
			json const body = json::parse(req.body);

			std::unique_lock lock(m_mutex);
			PlayerSettings changed = m_settings;
			changed.AudioDevice = body.value("audioDevice", changed.AudioDevice);
			changed.Volume = std::clamp(body.value("volume", changed.Volume), 0, 100);
			changed.Multisync = body.value("multisync", changed.Multisync);
			changed.Follow = body.value("follow", changed.Follow);
			Require(!changed.Follow || !m_forceMultisync, "This player was started with --multisync, so others follow it.", 409);
			if (changed.Follow != m_settings.Follow)
			{
				m_follower.SetEnabled(false);
				m_player.StopSequence();
				m_playlists.StopPlaying();
				m_playlists.ResumeSchedule();
				m_player.SetLastError({});
				if (m_discovery)
				{
					m_discovery->SetRemote(changed.Follow);
				}
			}
			changed.SerialPorts = body.value("serialPorts", changed.SerialPorts);
			if (body.contains("colorlight"))
			{
				changed.Colorlight = ColorlightFromJson(body.at("colorlight"), changed.Colorlight);
			}
			if (body.contains("oled"))
			{
				changed.Oled = OledFromJson(body.at("oled"), changed.Oled);
			}
			if (body.contains("remoteFalcon"))
			{
				changed.Remote = RemoteFromJson(body.at("remoteFalcon"), changed.Remote);
			}
			m_settings = changed;
			ApplySettings();
			bool const saved = SaveSettings();
			OledSettings const oled = m_settings.Oled;
			RemoteFalconSettings const remote = ActiveRemote();
			// Outside the lock: stopping the screen waits for its thread, which
			// takes the lock to find out what to show.
			lock.unlock();
			m_oled.Configure(oled);
			m_remote.Configure(remote);
			Require(saved, "Could not write to the show folder. The change works until the player restarts.", 500);
			Send(res, json::object());
		}));
}

void WebServer::AddRemoteRoutes()
{
	m_impl->Server.Post("/api/remotefalcon/sync", Guarded([this](auto const&, auto& res)
		{
			RemoteFalconSettings remote;
			{
				std::lock_guard const lock(m_mutex);
				remote = m_settings.Remote;
			}
			std::string const problem = m_remote.Sync(remote);
			Require(problem.empty(), problem, 409);
			{
				std::lock_guard const lock(m_mutex);
				remote = ActiveRemote();
			}
			m_remote.Configure(remote);
			Send(res, json::object());
		}));
}

void WebServer::AddClockRoute()
{
	m_impl->Server.Post("/api/clock", Guarded([this](auto const& req, auto& res)
		{
			auto const received = std::chrono::system_clock::now();
			json const body = json::parse(req.body);
			int64_t const wanted = body.at("time").template get<int64_t>();
			std::string const zone = body.at("timeZone").template get<std::string>();

			Require(SystemClock::IsSupported(), "Set the clock in the settings of this computer.", 404);
			// 2024 to 2100. A phone can be wrong as well.
			Require(wanted > 1704067200000 && wanted < 4102444800000, "That time cannot be right.");
			Require(SystemClock::IsKnownZone(zone), "This system does not know the time zone " + zone + ".");

			std::lock_guard const lock(m_mutex);
			// NTP is more exact than a phone, and would set it back anyway.
			int64_t const current = std::chrono::duration_cast<std::chrono::milliseconds>(received.time_since_epoch()).count();
			if (!SystemClock::IsSynchronised() && std::abs(wanted - current) > 2000)
			{
				std::string const problem = SystemClock::Set(wanted);
				Require(problem.empty(), problem, 403);
				m_logger->info("Clock set from the web interface, by {} seconds", (wanted - current) / 1000);
			}

			// Not kept when it is the system's own, so that changing it there
			// later still has an effect.
			m_settings.TimeZone = zone == SystemClock::SystemZone() ? std::string() : zone;
			SystemClock::UseZone(m_settings.TimeZone);
			Require(SaveSettings(), "Could not write to the show folder. The time zone works until the player restarts.", 500);
			Send(res, Status());
		}));
}

void WebServer::AddNetworkRoutes()
{
	auto& server = m_impl->Server;

	server.Get("/api/network", Guarded([this](auto const&, auto& res)
		{
			bool const available = NetworkConfig::IsAvailable();
			json interfaces = json::array();
			if (available)
			{
				for (auto const& entry : NetworkConfig::List())
				{
					interfaces.push_back({
						{ "name", entry.Name },
						{ "type", entry.Type },
						{ "connection", entry.Connection },
						{ "connected", entry.Connected },
						{ "dhcp", entry.Settings.Dhcp },
						{ "address", entry.Settings.Address },
						{ "prefix", entry.Settings.Prefix },
						{ "gateway", entry.Settings.Gateway },
						{ "dns", entry.Settings.Dns },
					});
				}
			}
			Send(res, {
				{ "available", available },
				{ "allowed", available && NetworkConfig::IsAllowed() },
				{ "hostname", m_identity.HostName },
				{ "interfaces", interfaces },
			});
		}));

	server.Put("/api/network", Guarded([this](auto const& req, auto& res)
		{
			json const body = json::parse(req.body);
			NetworkSettings settings;
			settings.Dhcp = body.at("dhcp").template get<bool>();
			if (!settings.Dhcp)
			{
				settings.Address = body.at("address").template get<std::string>();
				settings.Prefix = body.at("prefix").template get<int>();
				settings.Gateway = body.value("gateway", std::string());
				settings.Dns = body.value("dns", std::vector<std::string>{});
			}
			std::string const problem = m_network.Apply(body.at("interface").template get<std::string>(), settings);
			Require(problem.empty(), problem, 409);
			Send(res, json::object());
		}));

	server.Post("/api/network/keep", Guarded([this](auto const&, auto& res)
		{
			std::string const problem = m_network.Keep();
			Require(problem.empty(), problem, 409);
			Send(res, json::object());
		}));

	// Also dismisses the message about a change that did not work out.
	server.Post("/api/network/undo", Guarded([this](auto const&, auto& res)
		{
			m_network.Undo();
			Send(res, json::object());
		}));
}

json WebServer::SerialStatus() const
{
	json outputs = json::array();
	for (auto const& [port, type] : m_player.GetSerialOutputs())
	{
		auto const mapped = m_settings.SerialPorts.find(port);
		outputs.push_back({ { "port", port }, { "type", type },
			{ "device", mapped == m_settings.SerialPorts.end() ? port : mapped->second } });
	}
	return outputs;
}

json WebServer::ColorlightStatus() const
{
	json ports = json::array();
	for (auto const& [name, detail] : RawEthernet::listInterfaces())
	{
		ports.push_back({ { "name", name }, { "detail", detail } });
	}
	json status = ColorlightToJson(m_settings.Colorlight);
	status["ports"] = std::move(ports);
	status["error"] = m_settings.Colorlight.Interface.empty() ? std::string()
		: ColorlightOutput::Check(m_settings.Colorlight.Interface);
	return status;
}

void WebServer::CheckUpload(std::string const& name, uint64_t size) const
{
	Require(FileLibrary::IsSafeName(name), "That file name cannot be used. Rename the file and try again.");
	Require(FileLibrary::KindOf(name) != FileKind::Unsupported,
		name + " is not a type this player can use. It takes fseq, mp3, wav and flac files, and xlights_networks.xml.", 415);

	std::error_code ec;
	auto const space = fs::space(m_files.Root(), ec);
	Require(ec || space.available > kReservedSpace + size, "There is not enough free space for " + name + ".", 507);
}

void WebServer::AddFileRoutes()
{
	auto& server = m_impl->Server;

	server.Get("/api/files", Guarded([this](auto const&, auto& res)
		{
			json files = json::array();
			for (auto const& file : m_files.List())
			{
				json entry{
					{ "path", file.Path },
					{ "name", file.Name },
					{ "kind", file.Kind == FileKind::Sequence ? "sequence" : "audio" },
					{ "size", file.Size },
				};
				if (file.Kind == FileKind::Sequence)
				{
					entry["durationMs"] = file.DurationMS;
					entry["channels"] = file.Channels;
					entry["media"] = file.Media;
				}
				files.push_back(std::move(entry));
			}
			Send(res, files);
		}));

	// The body is the file itself, written straight to disk as it arrives, so
	// a sequence larger than a Pi's memory is not a problem.
	server.Put("/api/files", [this](httplib::Request const& req, httplib::Response& res,
		httplib::ContentReader const& read)
		{
			fs::path upload;
			Guarded([&](auto const&, auto&)
				{
					std::string const name = req.get_param_value("name");
					CheckUpload(name, req.get_header_value_u64("Content-Length"));
					FileKind const kind = FileLibrary::KindOf(name);

					upload = m_files.NewUploadPath();
					std::ofstream output(upload, std::ios::binary | std::ios::trunc);
					bool const received = read([&](char const* data, size_t length)
						{
							output.write(data, static_cast<std::streamsize>(length));
							return output.good();
						});
					output.close();
					Require(output.good(), "Could not write " + name + " to the show folder.", 500);
					Require(received, "The upload of " + name + " was cut off.");

					std::string const problem = m_files.Accept(upload, name);
					Require(problem.empty(), problem);
					m_logger->info("Uploaded {}", name);

					if (kind == FileKind::Networks || kind == FileKind::Universes)
					{
						std::lock_guard const lock(m_mutex);
						m_player.ReloadOutputs();
						m_player.SetLastError({});
					}
					Send(res, json::object());
				})(req, res);

			if (!upload.empty())
			{
				std::error_code ec;
				fs::remove(upload, ec);
			}
		});

	server.Delete("/api/files", Guarded([this](auto const& req, auto& res)
		{
			auto const path = m_files.Find(req.get_param_value("path"));
			Require(path.has_value(), "That file no longer exists.", 404);

			std::error_code ec;
			fs::remove(*path, ec);
			Require(ec != std::errc::permission_denied,
				"The file cannot be deleted. If it is playing, stop it and try again.", 409);
			Require(!ec, "Could not delete the file: " + ec.message(), 500);
			m_logger->info("Deleted {}", path->string());
			Send(res, json::object());
		}));
}

void WebServer::AddPlaybackRoutes()
{
	auto& server = m_impl->Server;

	// Either a playlist, optionally from an item and repeating, or a single
	// sequence.
	server.Post("/api/play", Guarded([this](auto const& req, auto& res)
		{
			json const body = json::parse(req.body);

			std::lock_guard const lock(m_mutex);
			Require(!m_settings.Follow, "This player is in remote mode and plays what the player it follows does. Change that under Settings.", 409);
			std::string name;
			std::vector<PlayListItem> items;
			if (body.contains("playlist"))
			{
				name = body.at("playlist").template get<std::string>();
				auto const playlist = m_playlists.GetPlayList(name);
				Require(playlist.has_value(), "There is no playlist called " + name + ".", 404);
				items = playlist->get().PlayListItems;
				Require(!items.empty(), name + " has no sequences in it.");
			}
			else
			{
				items.emplace_back(body.at("sequence").template get<std::string>(), body.value("media", std::string()));
			}

			int const index = body.value("index", 0);
			Require(index >= 0 && static_cast<size_t>(index) < items.size(), "That item is no longer in the playlist.");

			m_player.StopSequence();
			bool const started = m_playlists.PlayManual(name, std::move(items), index, body.value("repeat", false));
			Require(started, m_player.GetLastError(), 409);
			Send(res, Status());
		}));

	server.Post("/api/stop", Guarded([this](auto const&, auto& res)
		{
			std::lock_guard const lock(m_mutex);
			Require(!m_settings.Follow, "This player is in remote mode. Stop the player it follows instead.", 409);
			m_player.StopSequence();
			m_playlists.StopPlaying();
			m_player.SetLastError({});
			Send(res, Status());
		}));

	// Ends this sequence; the scheduler tick moves on to the next one.
	server.Post("/api/skip", Guarded([this](auto const&, auto& res)
		{
			std::lock_guard const lock(m_mutex);
			Require(!m_settings.Follow, "This player is in remote mode. Stop the player it follows instead.", 409);
			m_player.StopSequence();
			Send(res, Status());
		}));

	server.Post("/api/resume", Guarded([this](auto const&, auto& res)
		{
			std::lock_guard const lock(m_mutex);
			m_playlists.ResumeSchedule();
			Send(res, Status());
		}));
}
