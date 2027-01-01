#ifndef OUTPUTMANAGER_H
#define OUTPUTMANAGER_H

#include "BaseOutput.h"
#include "ColorlightOutput.h"

#include "spdlog/spdlog.h"

#include <cstdint>
#include <map>
#include <memory>
#include <utility>
#include <string>
#include <vector>

class OutputManager
{
public:

    OutputManager();
    // Reads xlights_networks.xml.
    bool LoadOutputs(std::string const& outputConfig);

    // Reads co-universes.json, the network outputs as FPP stores them and as
    // xLights' FPP Connect sends them. They take the place of the network
    // outputs loaded so far. Serial outputs stay, since this file has none.
    bool LoadFppUniverses(std::string const& path);

    // LED panels, which neither file describes. Call after loading those.
    void AddColorlight(ColorlightSettings const& settings);

    // Which port to use for a port name in the configuration, for a setup made
    // on another computer. Applied to what is loaded afterwards.
    void SetSerialPorts(std::map<std::string, std::string> ports) { m_serialPorts = std::move(ports); }

    // Port names of the serial outputs, as they appear in the configuration.
    [[nodiscard]] std::vector<std::pair<std::string, std::string>> const& GetSerialOutputs() const { return m_serialOutputs; }

    // The channels sent anywhere, as "0-511,1024-1535", counting from 0.
    [[nodiscard]] std::string GetChannelRanges() const;

    bool OpenOutputs();
    void CloseOutputs();
    void OutputData(uint8_t* data);
    uint64_t getChannelCount()const{ return m_channelCount;}
    [[nodiscard]] size_t GetOutputCount() const { return m_outputs.size(); }

private:
    void AddDDP(std::string const& name, std::string const& ip, uint64_t start, uint64_t channels,
        uint16_t packetSize, bool keepChannels, bool active);
    void AddUniverses(bool e131, std::string const& name, std::string const& ip, uint32_t universe,
        uint64_t start, uint64_t channels, uint64_t perUniverse, bool active);
    void AddSerial(std::unique_ptr<BaseOutput> output, std::string const& type, std::string const& name,
        std::string const& port, uint64_t start, uint64_t channels, bool active);

    // The player holds this many channels; sending more would read past them.
    [[nodiscard]] bool Fits(std::string const& name, uint64_t start, uint64_t channels) const;

    std::map<std::string, std::string> m_serialPorts;
    std::vector<std::pair<std::string, std::string>> m_serialOutputs; // port, type
    std::vector<std::unique_ptr<BaseOutput>> m_outputs;
    std::shared_ptr<spdlog::logger> m_logger{ nullptr };

    uint64_t m_channelCount{0};
};

#endif