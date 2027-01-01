#include "OutputManager.h"

#include "ArtNetOutput.h"
#include "DDPOutput.h"
#include "DMXOutput.h"
#include "E131Output.h"
#include "OpenDMXOutput.h"
#include "RenardOutput.h"

#include "tinyxml2.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <fstream>

namespace
{
	// tinyxml2 returns nullptr for a missing attribute; constructing a
	// std::string from that is undefined behaviour.
	std::string AttrOr(tinyxml2::XMLElement const* element, char const* name, std::string const& fallback)
	{
		char const* const value = element->Attribute(name);
		if (value == nullptr || *value == '\0')
		{
			return fallback;
		}
		return value;
	}

	uint64_t AttrNumOr(tinyxml2::XMLElement const* element, char const* name, uint64_t fallback)
	{
		std::string const value = AttrOr(element, name, std::string());
		if (value.empty())
		{
			return fallback;
		}
		try
		{
			return std::stoull(value);
		}
		catch (std::exception const&)
		{
			return fallback;
		}
	}
}

OutputManager::OutputManager():
		m_logger(spdlog::get("miniplayer"))
{

}

bool OutputManager::OpenOutputs()
{
	int opened{ 0 };
	int failed{ 0 };
	for (auto const& o : m_outputs)
	{
		if (!o->Enabled)
		{
			continue;
		}
		if (o->Open())
		{
			++opened;
		}
		else
		{
			++failed;
			m_logger->warn("Failed to open output {}", o->IP);
		}
	}
	m_logger->info("Opened {} of {} outputs", opened, opened + failed);
	return opened > 0;
}

void OutputManager::CloseOutputs()
{
	for (auto const& o : m_outputs)
	{
		o->Close();
	}
}

void OutputManager::OutputData(uint8_t* data)
{
	//TODO: multithread
	for (auto const& o : m_outputs)
	{
		o->OutputFrame(data);
	}
}

bool OutputManager::LoadOutputs(std::string const& outputConfig)
{
	using namespace tinyxml2;
	XMLDocument xmlNetworks;
	
	// Load the XML file into the Doc instance
	auto work = xmlNetworks.LoadFile(outputConfig.c_str());
	if (work != XML_SUCCESS)
	{
		m_logger->warn("Failed to read XML");
		return false;
	}
	// Get root Element
	XMLElement * rootXML = xmlNetworks.RootElement();

	if (!rootXML)
	{
		m_logger->warn("Failed to read XML");
		return false;
	}
	
	uint64_t startChannel{ 1 };
	XMLElement * controllerXML = rootXML->FirstChildElement("Controller"); 

	while(controllerXML)
	{
		// xLights writes "Active", "Inactive" or "xLights Only". Only "Inactive"
		// means do not send. Note this must compare the string, not the pointer.
		std::string const activeState = AttrOr(controllerXML, "ActiveState", "Active");
		bool const active = (activeState != "Inactive");

		std::string const name = AttrOr(controllerXML, "Name", "<unnamed>");
		XMLElement * networkXML = controllerXML->FirstChildElement("network");

		while(networkXML)
		{
			std::string const nType = AttrOr(networkXML, "NetworkType", std::string());
			std::string const ipAddress = AttrOr(networkXML, "ComPort", std::string());
			uint64_t const iChannels = AttrNumOr(networkXML, "MaxChannels", 0);
			uint32_t const universe = static_cast<uint32_t>(AttrNumOr(networkXML, "BaudRate", 1));

			if ("DDP" == nType)
			{
				AddDDP(name, ipAddress, startChannel, iChannels,
					static_cast<uint16_t>(AttrNumOr(networkXML, "ChannelsPerPacket", 1440)),
					AttrNumOr(networkXML, "KeepChannelNumbers", 1) != 0, active);
			}
			else if ("E131" == nType || "ArtNet" == nType)
			{
				// A single xLights network row can span several universes.
				AddUniverses("E131" == nType, name, ipAddress, universe, startChannel, iChannels,
					std::min<uint64_t>(iChannels, 512), active);
			}
			else if ("DMX" == nType)
			{
				// Baud is fixed by the protocol itself, not read from the XML.
				AddSerial(std::make_unique<DMXOutput>(), nType, name, ipAddress, startChannel, iChannels, active);
			}
			else if ("OpenDMX" == nType)
			{
				AddSerial(std::make_unique<OpenDMXOutput>(), nType, name, ipAddress, startChannel, iChannels, active);
			}
			else if ("Renard" == nType)
			{
				auto renard = std::make_unique<RenardOutput>();
				renard->BaudRate = static_cast<uint32_t>(AttrNumOr(networkXML, "BaudRate", renard->BaudRate));
				AddSerial(std::move(renard), nType, name, ipAddress, startChannel, iChannels, active);
			}
			else
			{
				m_logger->warn("Unsupported output type '{}' on controller '{}', {} channels will be skipped",
					nType, name, iChannels);
			}
			startChannel += iChannels;

			networkXML = networkXML->NextSiblingElement("network");
		}

		controllerXML = controllerXML->NextSiblingElement("Controller");
	}

	m_channelCount = (startChannel - 1);
	m_logger->info("Loaded {} outputs, {} channels total", m_outputs.size(), m_channelCount);
	return true;
}

bool OutputManager::Fits(std::string const& name, uint64_t start, uint64_t channels) const
{
	constexpr uint64_t limit = 8192 * 1024;
	if (start >= 1 && channels >= 1 && start <= limit && channels <= limit - (start - 1))
	{
		return true;
	}
	if (channels > 0)
	{
		m_logger->warn("Skipping an output of '{}' with impossible channels: {} from {}", name, channels, start);
	}
	return false;
}

void OutputManager::AddDDP(std::string const& name, std::string const& ip, uint64_t start, uint64_t channels,
	uint16_t packetSize, bool keepChannels, bool active)
{
	if (!Fits(name, start, channels))
	{
		return;
	}
	auto ddp = std::make_unique<DDPOutput>();
	ddp->IP = ip;
	// The output's packet buffer has room for this much.
	ddp->PacketSize = std::clamp<uint16_t>(packetSize, 1, 1440);
	ddp->KeepChannels = keepChannels;
	ddp->StartChannel = start;
	ddp->Channels = channels;
	ddp->Enabled = active;
	m_outputs.push_back(std::move(ddp));

	m_logger->debug("Adding Output '{}' type: DDP ip: {} channels: {}-{}", name, ip, start, start + channels - 1);
}

void OutputManager::AddUniverses(bool e131, std::string const& name, std::string const& ip, uint32_t universe,
	uint64_t start, uint64_t channels, uint64_t perUniverse, bool active)
{
	if (!Fits(name, start, channels) || perUniverse == 0)
	{
		return;
	}
	perUniverse = std::min<uint64_t>(perUniverse, 512);

	// Each universe is a separate packet on the wire, so it needs its own output.
	while (channels > 0)
	{
		uint16_t const packetSize = static_cast<uint16_t>(std::min(channels, perUniverse));
		auto const add = [&](auto output)
			{
				output->IP = ip;
				output->PacketSize = packetSize;
				output->Universe = universe;
				output->StartChannel = start;
				output->Channels = packetSize;
				output->Enabled = active;
				m_outputs.push_back(std::move(output));
			};
		if (e131)
		{
			add(std::make_unique<E131Output>());
		}
		else
		{
			add(std::make_unique<ArtNetOutput>());
		}

		m_logger->debug("Adding Output '{}' type: {} ip: {} universe: {} channels: {}-{}",
			name, e131 ? "E131" : "ArtNet", ip, universe, start, start + packetSize - 1);

		channels -= packetSize;
		start += packetSize;
		++universe;
	}
}

void OutputManager::AddSerial(std::unique_ptr<BaseOutput> output, std::string const& type, std::string const& name,
	std::string const& port, uint64_t start, uint64_t channels, bool active)
{
	if (!Fits(name, start, channels))
	{
		return;
	}
	auto const mapped = m_serialPorts.find(port);
	output->IP = mapped == m_serialPorts.end() ? port : mapped->second;
	output->StartChannel = start;
	output->Channels = channels;
	output->Enabled = active;

	m_logger->debug("Adding Output '{}' type: {} port: {} channels: {}-{}",
		name, type, output->IP, start, start + channels - 1);
	m_outputs.push_back(std::move(output));
	m_serialOutputs.emplace_back(port, type);
}

void OutputManager::AddColorlight(ColorlightSettings const& settings)
{
	if (settings.Interface.empty() || !Fits("Colorlight", settings.StartChannel, settings.Channels()))
	{
		return;
	}
	auto output = std::make_unique<ColorlightOutput>(settings);
	uint64_t const last = output->StartChannel + output->Channels - 1;
	m_channelCount = std::max(m_channelCount, last);
	m_logger->debug("Adding Output Colorlight {}x{} on {} channels: {}-{}",
		settings.Width, settings.Height, settings.Interface, output->StartChannel, last);
	m_outputs.push_back(std::move(output));
}

bool OutputManager::LoadFppUniverses(std::string const& path)
{
	std::ifstream input(path);
	nlohmann::json const doc = input.is_open() ? nlohmann::json::parse(input, nullptr, false) : nlohmann::json();
	if (!doc.is_object())
	{
		m_logger->warn("Failed to read {}", path);
		return false;
	}

	std::erase_if(m_outputs, [](auto const& output) { return dynamic_cast<SerialOutput*>(output.get()) == nullptr; });

	auto const number = [](nlohmann::json const& object, char const* key, int64_t fallback)
		{
			auto const found = object.find(key);
			return found != object.end() && found->is_number() ? found->get<int64_t>() : fallback;
		};
	auto const text = [](nlohmann::json const& object, char const* key)
		{
			auto const found = object.find(key);
			return found != object.end() && found->is_string() ? found->get<std::string>() : std::string();
		};

	for (auto const& output : doc.value("channelOutputs", nlohmann::json::array()))
	{
		if (!output.is_object() || text(output, "type") != "universes" || number(output, "enabled", 0) == 0 ||
			!output.contains("universes") || !output.at("universes").is_array())
		{
			continue;
		}
		for (auto const& entry : output.at("universes"))
		{
			if (!entry.is_object())
			{
				continue;
			}
			std::string const name = text(entry, "description");
			std::string const ip = text(entry, "address");
			bool const active = number(entry, "active", 0) != 0;
			uint64_t const start = static_cast<uint64_t>(std::max<int64_t>(0, number(entry, "startChannel", 0)));
			uint64_t const channels = static_cast<uint64_t>(std::max<int64_t>(0, number(entry, "channelCount", 0)));
			uint32_t const universe = static_cast<uint32_t>(number(entry, "id", 1));
			// One entry can stand for a run of universes of the same size.
			uint64_t const count = static_cast<uint64_t>(std::clamp<int64_t>(number(entry, "universeCount", 1), 1, 65535));

			// The numbers FPP uses, see UDPOutput.cpp in FPP.
			switch (int64_t const type = number(entry, "type", -1); type)
			{
			case 0:
				AddUniverses(true, name, "MULTICAST", universe, start, channels * count, channels, active);
				break;
			case 1:
				AddUniverses(true, name, ip, universe, start, channels * count, channels, active);
				break;
			case 2:
				AddUniverses(false, name, "MULTICAST", universe, start, channels * count, channels, active);
				break;
			case 3:
			case 9:
				AddUniverses(false, name, ip, universe, start, channels * count, channels, active);
				break;
			case 4: // keeps the channel numbers
			case 5: // counts from the controller's first channel
				AddDDP(name, ip, start, channels, 1440, type == 4, active);
				break;
			default:
				m_logger->warn("Unsupported output type {} on controller '{}', {} channels will be skipped",
					type, name, channels);
				break;
			}
		}
	}

	m_channelCount = 0;
	for (auto const& output : m_outputs)
	{
		m_channelCount = std::max(m_channelCount, output->StartChannel + output->Channels - 1);
	}
	m_logger->info("Loaded {} outputs from FPP Connect, {} channels total", m_outputs.size(), m_channelCount);
	return true;
}

std::string OutputManager::GetChannelRanges() const
{
	std::vector<std::pair<uint64_t, uint64_t>> ranges;
	for (auto const& output : m_outputs)
	{
		if (output->Enabled)
		{
			ranges.emplace_back(output->StartChannel - 1, output->StartChannel + output->Channels - 2);
		}
	}
	std::sort(ranges.begin(), ranges.end());

	std::vector<std::pair<uint64_t, uint64_t>> merged;
	for (auto const& range : ranges)
	{
		if (!merged.empty() && range.first <= merged.back().second + 1)
		{
			merged.back().second = std::max(merged.back().second, range.second);
		}
		else
		{
			merged.push_back(range);
		}
	}

	std::string text;
	for (auto const& [first, last] : merged)
	{
		text += (text.empty() ? "" : ",") + std::to_string(first) + "-" + std::to_string(last);
	}
	return text;
}
