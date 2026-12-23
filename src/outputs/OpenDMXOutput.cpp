#include "OpenDMXOutput.h"

#include <algorithm>
#include <cstring>

bool OpenDMXOutput::Open()
{
	if (IP.empty() || !Enabled)
	{
		return false;
	}
	m_data.assign(std::min<uint64_t>(Channels, kMaxChannels) + 1, 0); // start code first
	return OpenSerial(kBaudRate, true, true);
}

void OpenDMXOutput::OutputFrame(uint8_t* data)
{
	if (!Enabled || !IsOpen() || m_data.empty())
	{
		return;
	}
	memcpy(&m_data[1], &data[StartChannel - 1], m_data.size() - 1);
	Submit(m_data);
}

void OpenDMXOutput::Close()
{
	CloseSerial();
}
