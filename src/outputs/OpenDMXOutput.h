#ifndef OPENDMXOUTPUT_H
#define OPENDMXOUTPUT_H

#include "SerialOutput.h"

#include <vector>

// Plain DMX512 from a bare USB to RS485 adapter, such as the Enttec Open DMX
// USB and the many like it. Unlike the Pro there is no firmware to add the
// framing, so the break comes from here: break, start code, up to 512 channels
// at 250000 baud 8N2. xLights calls this network type "OpenDMX".
struct OpenDMXOutput : SerialOutput
{
	bool Open() override;
	void Close() override;
	void OutputFrame(uint8_t* data) override;

	static constexpr uint32_t kBaudRate = 250000;
	static constexpr uint32_t kMaxChannels = 512;

private:
	std::vector<uint8_t> m_data;
};

#endif
