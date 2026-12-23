#include "SerialOutput.h"

bool SerialOutput::OpenSerial(uint32_t baudRate, bool twoStopBits, bool sendBreak)
{
	CloseSerial();
	if (!m_sender.Open(IP, baudRate, twoStopBits))
	{
		return false;
	}
	m_sendBreak = sendBreak;
	m_stop = false;
	m_waiting = false;
	m_thread = std::thread(&SerialOutput::SendLoop, this);
	return true;
}

void SerialOutput::CloseSerial()
{
	if (m_thread.joinable())
	{
		{
			std::lock_guard const lock(m_mutex);
			m_stop = true;
		}
		m_wake.notify_one();
		m_thread.join();
	}
	m_sender.Close();
}

void SerialOutput::Submit(std::vector<uint8_t> const& frame)
{
	{
		std::lock_guard const lock(m_mutex);
		m_next = frame;
		m_waiting = true;
	}
	m_wake.notify_one();
}

void SerialOutput::SendLoop()
{
	std::vector<uint8_t> frame;
	while (true)
	{
		{
			std::unique_lock lock(m_mutex);
			m_wake.wait(lock, [this] { return m_waiting || m_stop; });
			if (!m_waiting)
			{
				return;
			}
			frame.swap(m_next);
			m_waiting = false;
		}
		if (m_sendBreak)
		{
			m_sender.SendBreak();
		}
		m_sender.Send(frame.data(), frame.size());
		// Without this the kernel's buffer takes several frames at once, and a
		// break would land in the middle of the frame before it.
		m_sender.Drain();
	}
}
