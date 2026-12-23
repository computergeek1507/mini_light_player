#include "NetworkConfig.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string_view>

#ifdef __linux__
#include <cerrno>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace std::chrono_literals;

namespace
{
	std::optional<uint32_t> ParseAddress(std::string const& text)
	{
		unsigned a{ 0 }, b{ 0 }, c{ 0 }, d{ 0 };
		char rest{ 0 };
		if (text.find_first_not_of("0123456789.") != std::string::npos || text.size() > 15 ||
			std::sscanf(text.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &rest) != 4 ||
			a > 255 || b > 255 || c > 255 || d > 255)
		{
			return std::nullopt;
		}
		return (a << 24) | (b << 16) | (c << 8) | d;
	}

	// An address one machine can have.
	bool IsUsable(uint32_t address)
	{
		uint32_t const first = address >> 24;
		return first != 0 && first != 127 && first < 224;
	}
}

std::string NetworkConfig::Check(NetworkSettings const& settings)
{
	if (settings.Dhcp)
	{
		return {};
	}
	auto const address = ParseAddress(settings.Address);
	if (!address || !IsUsable(*address))
	{
		return "Enter an address such as 192.168.1.50.";
	}
	if (settings.Prefix < 1 || settings.Prefix > 30)
	{
		return "Enter a subnet mask such as 255.255.255.0.";
	}
	uint32_t const mask = ~uint32_t{ 0 } << (32 - settings.Prefix);
	if ((*address & ~mask) == 0 || (*address & ~mask) == ~mask)
	{
		return settings.Address + " stands for the whole network and cannot be the address of the player.";
	}
	if (!settings.Gateway.empty())
	{
		auto const gateway = ParseAddress(settings.Gateway);
		if (!gateway || !IsUsable(*gateway))
		{
			return "Enter a gateway such as 192.168.1.1, or leave it empty.";
		}
		if (*gateway == *address)
		{
			return "The gateway is the router, so it cannot have the player's own address.";
		}
		if ((*gateway & mask) != (*address & mask))
		{
			return "The gateway " + settings.Gateway + " is not in the same network as " + settings.Address + ".";
		}
	}
	for (auto const& server : settings.Dns)
	{
		if (auto const parsed = ParseAddress(server); !parsed || !IsUsable(*parsed))
		{
			return server + " is not the address of a DNS server.";
		}
	}
	return settings.Dns.size() > 3 ? "Enter three DNS servers at most." : std::string();
}

NetworkConfig::NetworkConfig() : m_logger(spdlog::get("miniplayer"))
{
}

NetworkConfig::~NetworkConfig()
{
	{
		std::lock_guard const lock(m_mutex);
		m_stop = true;
	}
	m_wake.notify_all();
	if (m_thread.joinable())
	{
		m_thread.join();
	}
}

NetworkConfig::Progress NetworkConfig::GetProgress() const
{
	std::lock_guard const lock(m_mutex);
	Progress progress{ m_state, m_interface, 0, m_message };
	if (m_state == State::Trial)
	{
		auto const left = std::chrono::duration_cast<std::chrono::seconds>(m_deadline - std::chrono::steady_clock::now());
		progress.SecondsLeft = std::max(0, static_cast<int>(left.count()));
	}
	return progress;
}

void NetworkConfig::Finish(std::string message)
{
	std::lock_guard const lock(m_mutex);
	m_state = State::Idle;
	m_message = std::move(message);
}

std::string NetworkConfig::Keep()
{
	std::lock_guard const lock(m_mutex);
	if (m_state != State::Trial)
	{
		return "There is no change to keep. It may have been undone already.";
	}
	m_keep = true;
	m_wake.notify_all();
	return {};
}

void NetworkConfig::Undo()
{
	std::lock_guard const lock(m_mutex);
	m_message.clear();
	m_undo = true;
	m_wake.notify_all();
}

#ifdef __linux__

extern char** environ;

namespace
{
	struct Result
	{
		int Code{ -1 };
		std::string Output;
	};

	// Without a shell, so nothing in the arguments needs quoting.
	Result Nmcli(std::vector<std::string> arguments)
	{
		arguments.insert(arguments.begin(), "nmcli");
		std::vector<char*> argv;
		for (auto& argument : arguments)
		{
			argv.push_back(argument.data());
		}
		argv.push_back(nullptr);

		// Its messages and state names are translated otherwise.
		std::string language = "LC_ALL=C";
		std::vector<char*> environment;
		for (char** entry = environ; *entry != nullptr; ++entry)
		{
			if (!std::string_view(*entry).starts_with("LC_ALL="))
			{
				environment.push_back(*entry);
			}
		}
		environment.push_back(language.data());
		environment.push_back(nullptr);

		int out[2];
		if (pipe2(out, O_CLOEXEC) != 0)
		{
			return {};
		}
		posix_spawn_file_actions_t actions;
		posix_spawn_file_actions_init(&actions);
		posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
		posix_spawn_file_actions_adddup2(&actions, out[1], STDERR_FILENO);
		pid_t child{ -1 };
		int const error = posix_spawnp(&child, "nmcli", &actions, nullptr, argv.data(), environment.data());
		posix_spawn_file_actions_destroy(&actions);
		close(out[1]);
		if (error != 0)
		{
			close(out[0]);
			return {};
		}

		Result result;
		char buffer[1024];
		while (true)
		{
			ssize_t const length = read(out[0], buffer, sizeof(buffer));
			if (length < 0 && errno == EINTR)
			{
				continue;
			}
			if (length <= 0)
			{
				break;
			}
			result.Output.append(buffer, static_cast<size_t>(length));
		}
		close(out[0]);
		int status{ 0 };
		while (waitpid(child, &status, 0) < 0 && errno == EINTR)
		{
		}
		result.Code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
		return result;
	}

	std::vector<std::string> Lines(std::string const& text)
	{
		std::vector<std::string> lines;
		size_t start = 0;
		for (size_t end = text.find('\n'); end != std::string::npos; end = text.find('\n', start))
		{
			lines.push_back(text.substr(start, end - start));
			start = end + 1;
		}
		if (start < text.size())
		{
			lines.push_back(text.substr(start));
		}
		return lines;
	}

	// Splits a line of nmcli's terse output, where a colon in a value is "\:".
	std::vector<std::string> Fields(std::string const& line)
	{
		std::vector<std::string> fields(1);
		for (size_t i = 0; i < line.size(); ++i)
		{
			if (line[i] == '\\' && i + 1 < line.size())
			{
				fields.back() += line[++i];
			}
			else if (line[i] == ':')
			{
				fields.emplace_back();
			}
			else
			{
				fields.back() += line[i];
			}
		}
		return fields;
	}

	// Several values in one field are separated by " | " or by commas.
	std::vector<std::string> Values(std::string const& text)
	{
		std::vector<std::string> values(1);
		for (char const c : text)
		{
			if (c == '|' || c == ',' || c == ' ')
			{
				if (!values.back().empty())
				{
					values.emplace_back();
				}
			}
			else
			{
				values.back() += c;
			}
		}
		if (values.back().empty())
		{
			values.pop_back();
		}
		return values;
	}

	void ReadAddress(std::string const& text, NetworkSettings& settings)
	{
		auto const values = Values(text);
		if (values.empty())
		{
			return;
		}
		auto const slash = values.front().find('/');
		settings.Address = values.front().substr(0, slash);
		settings.Prefix = slash == std::string::npos ? 24 : std::atoi(values.front().c_str() + slash + 1);
	}

	std::vector<std::string> const kStored{ "ipv4.method", "ipv4.addresses", "ipv4.gateway", "ipv4.dns" };

	// The stored settings of a connection as nmcli prints them, which it also
	// takes back.
	std::vector<std::string> ReadStored(std::string const& uuid)
	{
		std::vector<std::string> values;
		for (auto const& name : kStored)
		{
			auto const lines = Lines(Nmcli({ "-g", name, "connection", "show", "uuid", uuid }).Output);
			values.push_back(lines.empty() ? std::string() : lines.front());
		}
		return values;
	}

	std::vector<std::string> ToStored(NetworkSettings const& settings)
	{
		if (settings.Dhcp)
		{
			return { "auto", "", "", "" };
		}
		std::string servers;
		for (auto const& server : settings.Dns)
		{
			servers += (servers.empty() ? "" : ",") + server;
		}
		return { "manual", settings.Address + "/" + std::to_string(settings.Prefix), settings.Gateway, servers };
	}

	std::vector<std::string> Pairs(std::vector<std::string> const& values)
	{
		std::vector<std::string> arguments;
		for (size_t i = 0; i < kStored.size(); ++i)
		{
			arguments.push_back(kStored[i]);
			arguments.push_back(values[i]);
		}
		return arguments;
	}

	Result Modify(std::string const& uuid, std::vector<std::string> const& values, bool temporary)
	{
		std::vector<std::string> arguments{ "connection", "modify" };
		if (temporary)
		{
			arguments.push_back("--temporary");
		}
		arguments.insert(arguments.end(), { "uuid", uuid });
		auto const pairs = Pairs(values);
		arguments.insert(arguments.end(), pairs.begin(), pairs.end());
		return Nmcli(arguments);
	}

	Result Activate(std::string const& uuid, std::string const& device, int seconds)
	{
		return Nmcli({ "-w", std::to_string(seconds), "connection", "up", "uuid", uuid, "ifname", device });
	}

	std::string Reason(Result const& result)
	{
		if (result.Output.find("privileges") != std::string::npos || result.Output.find("authorized") != std::string::npos)
		{
			return "The player is not allowed to change the network. Run the installer again to give it permission.";
		}
		auto const lines = Lines(result.Output);
		std::string text = lines.empty() ? "NetworkManager did not answer." : lines.back();
		return text.starts_with("Error: ") ? text.substr(7) : text;
	}

	// The connection a device would use, for one that has none active: no
	// cable, or no DHCP server on a network of only controllers.
	std::string FindStored(std::string const& device, std::string const& type)
	{
		std::string spare;
		for (auto const& line : Lines(Nmcli({ "-t", "-f", "UUID,TYPE,DEVICE", "connection", "show" }).Output))
		{
			auto const fields = Fields(line);
			if (fields.size() < 3 || fields[1] != (type == "wifi" ? "802-11-wireless" : "802-3-ethernet") || !fields[2].empty())
			{
				continue;
			}
			auto const bound = Lines(Nmcli({ "-g", "connection.interface-name", "connection", "show", "uuid", fields[0] }).Output);
			if (!bound.empty() && bound.front() == device)
			{
				return fields[0];
			}
			if (bound.empty() || bound.front().empty())
			{
				spare = fields[0];
			}
		}
		return spare;
	}
}

bool NetworkConfig::IsAvailable()
{
	auto const result = Nmcli({ "-t", "-f", "RUNNING", "general" });
	return result.Code == 0 && result.Output.starts_with("running");
}

bool NetworkConfig::IsAllowed()
{
	std::string const text = Nmcli({ "-t", "general", "permissions" }).Output;
	return text.find("NetworkManager.settings.modify.system:yes") != std::string::npos &&
		text.find("NetworkManager.network-control:yes") != std::string::npos;
}

std::vector<NetworkInterface> NetworkConfig::List()
{
	std::vector<NetworkInterface> interfaces;
	for (auto const& line : Lines(Nmcli({ "-t", "-f", "DEVICE,TYPE,STATE,CON-UUID,CONNECTION", "device", "status" }).Output))
	{
		auto const fields = Fields(line);
		if (fields.size() < 5 || (fields[1] != "ethernet" && fields[1] != "wifi") || fields[2].starts_with("unmanaged"))
		{
			continue;
		}
		NetworkInterface entry{ fields[0], fields[1], fields[4], fields[3], fields[2] == "connected", {} };
		if (entry.Uuid.empty())
		{
			entry.Uuid = FindStored(entry.Name, entry.Type);
		}
		if (!entry.Uuid.empty())
		{
			auto const stored = ReadStored(entry.Uuid);
			entry.Settings.Dhcp = stored[0] != "manual";
			if (!entry.Settings.Dhcp)
			{
				ReadAddress(stored[1], entry.Settings);
				entry.Settings.Gateway = stored[2];
				entry.Settings.Dns = Values(stored[3]);
			}
		}
		if (entry.Settings.Dhcp && entry.Connected)
		{
			auto const current = [&](char const* field)
				{
					auto const lines = Lines(Nmcli({ "-g", field, "device", "show", entry.Name }).Output);
					return lines.empty() ? std::string() : lines.front();
				};
			ReadAddress(current("IP4.ADDRESS"), entry.Settings);
			entry.Settings.Gateway = current("IP4.GATEWAY");
			entry.Settings.Dns = Values(current("IP4.DNS"));
		}
		interfaces.push_back(std::move(entry));
	}
	return interfaces;
}

std::string NetworkConfig::Apply(std::string const& interfaceName, NetworkSettings const& settings)
{
	if (auto const problem = Check(settings); !problem.empty())
	{
		return problem;
	}
	auto const interfaces = List();
	auto const found = std::find_if(interfaces.begin(), interfaces.end(),
		[&](auto const& entry) { return entry.Name == interfaceName; });
	if (found == interfaces.end())
	{
		return "There is no network interface " + interfaceName + ".";
	}
	if (found->Uuid.empty() && found->Type == "wifi")
	{
		return "Connect to a Wi-Fi network first.";
	}

	std::lock_guard const lock(m_mutex);
	if (m_state != State::Idle)
	{
		return "Another network change is still waiting to be kept or undone.";
	}
	if (m_thread.joinable())
	{
		m_thread.join(); // it is done, and does not need the lock any more
	}
	m_state = State::Applying;
	m_interface = interfaceName;
	m_message.clear();
	m_keep = false;
	m_undo = false;
	m_thread = std::thread(&NetworkConfig::Run, this, *found, settings);
	return {};
}

void NetworkConfig::Run(NetworkInterface target, NetworkSettings settings)
{
	{
		// Time for the answer to reach the browser over the old address.
		std::unique_lock lock(m_mutex);
		if (m_wake.wait_for(lock, 1s, [this] { return m_stop; }))
		{
			return;
		}
	}
	m_logger->info("Trying network settings on {}: {}", target.Name,
		settings.Dhcp ? std::string("DHCP") : settings.Address + "/" + std::to_string(settings.Prefix));

	auto const wanted = ToStored(settings);
	bool const isNew = target.Uuid.empty();
	std::vector<std::string> before;
	Result result;
	if (isNew)
	{
		std::vector<std::string> arguments{ "connection", "add", "save", "no", "type", "ethernet",
			"con-name", target.Name, "ifname", target.Name };
		auto const pairs = Pairs(wanted);
		arguments.insert(arguments.end(), pairs.begin(), pairs.end());
		result = Nmcli(arguments);
		// "Connection 'eth0' (6383b6f7-...) successfully added."
		auto const close = result.Output.rfind(')');
		auto const open = result.Output.rfind('(', close);
		if (result.Code == 0 && open != std::string::npos && close != std::string::npos)
		{
			target.Uuid = result.Output.substr(open + 1, close - open - 1);
		}
	}
	else
	{
		before = ReadStored(target.Uuid);
		result = Modify(target.Uuid, wanted, true);
	}
	if (result.Code != 0 || target.Uuid.empty())
	{
		m_logger->error("Network settings refused: {}", result.Output);
		Finish(Reason(result));
		return;
	}

	std::string message;
	result = Activate(target.Uuid, target.Name, 45);
	if (result.Code != 0)
	{
		m_logger->error("Network settings do not work: {}", result.Output);
		message = settings.Dhcp ? "No address was handed out on " + target.Name + ", so the settings from before are back."
			: Reason(result) + " The settings from before are back.";
	}
	else
	{
		std::unique_lock lock(m_mutex);
		m_state = State::Trial;
		m_deadline = std::chrono::steady_clock::now() + kTrialTime;
		m_wake.wait_until(lock, m_deadline, [this] { return m_keep || m_undo || m_stop; });
		if (m_keep)
		{
			lock.unlock();
			result = Modify(target.Uuid, wanted, false);
			if (result.Code == 0)
			{
				m_logger->info("Network settings kept");
			}
			else
			{
				m_logger->error("Network settings could not be saved: {}", result.Output);
			}
			Finish(result.Code == 0 ? std::string() : "The settings work but could not be saved: " + Reason(result));
			return;
		}
		if (!m_undo && !m_stop)
		{
			message = "The change to " + target.Name + " was not confirmed in time, so the settings from before are back.";
		}
	}

	{
		std::lock_guard const lock(m_mutex);
		m_state = State::Undoing;
	}
	m_logger->info("Undoing the network settings on {}", target.Name);
	if (isNew)
	{
		Nmcli({ "connection", "delete", "uuid", target.Uuid });
	}
	else
	{
		Modify(target.Uuid, before, true);
		// Not waited for long: without a DHCP server it would never finish.
		Activate(target.Uuid, target.Name, 10);
	}
	Finish(std::move(message));
}

#else

bool NetworkConfig::IsAvailable() { return false; }
bool NetworkConfig::IsAllowed() { return false; }
std::vector<NetworkInterface> NetworkConfig::List() { return {}; }
std::string NetworkConfig::Apply(std::string const&, NetworkSettings const&) { return "Change this in the settings of this computer."; }
void NetworkConfig::Run(NetworkInterface, NetworkSettings) {}

#endif
