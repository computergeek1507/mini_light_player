#ifndef SERIALOUTPUT_H
#define SERIALOUTPUT_H

#include "BaseOutput.h"
#include "SerialSender.h"

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

// The serial counterpart of IPOutput. Here IP holds the port name, matching
// the ComPort attribute xLights uses for both.
//
// Each port has its own thread. A full Renard chain at 57600 baud takes about
// 180ms to send, and writing that from the playback thread would hold up every
// other controller. A frame that arrives while the previous one is still going
// out replaces any frame still waiting, so a slow port drops frames instead of
// falling behind the music.
struct SerialOutput : BaseOutput
{
	~SerialOutput() override { CloseSerial(); }

	// sendBreak: start every frame with a DMX break.
	bool OpenSerial(uint32_t baudRate, bool twoStopBits, bool sendBreak = false);

	// Waits for the last frame, which is the one that turns the lights off.
	void CloseSerial();

	void Submit(std::vector<uint8_t> const& frame);

	[[nodiscard]] bool IsOpen() const { return m_sender.IsOpen(); }

private:
	void SendLoop();

	SerialSender m_sender;
	bool m_sendBreak{ false };

	std::thread m_thread;
	std::mutex m_mutex;
	std::condition_variable m_wake;
	std::vector<uint8_t> m_next;
	bool m_waiting{ false };
	bool m_stop{ false };
};

#endif
