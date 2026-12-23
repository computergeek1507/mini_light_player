#include "SerialSender.h"

#include "spdlog/spdlog.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <thread>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

#ifdef __linux__
bool SetSerialSpeed(int fd, uint32_t baudRate); // SerialSpeed.cpp
#elif !defined(_WIN32)
static bool SetSerialSpeed(int fd, uint32_t baudRate)
{
	// On the BSDs and macOS a speed is simply its number.
	termios tty{};
	return tcgetattr(fd, &tty) == 0 && cfsetspeed(&tty, baudRate) == 0 && tcsetattr(fd, TCSANOW, &tty) == 0;
}
#endif

bool SerialSender::Open(std::string const& portName, uint32_t baudRate, bool twoStopBits)
{
	Close();
	auto logger = spdlog::get("miniplayer");

#ifdef _WIN32
	// COM10 and higher need the \\.\ prefix to open at all; harmless for COM1-9.
	std::string const path = "\\\\.\\" + portName;

	HANDLE handle = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr,
		OPEN_EXISTING, 0, nullptr);
	if (handle == INVALID_HANDLE_VALUE)
	{
		if (logger) logger->error("Unable to open serial port {}: error {}", portName, GetLastError());
		return false;
	}

	DCB dcb{};
	dcb.DCBlength = sizeof(dcb);
	if (!GetCommState(handle, &dcb))
	{
		if (logger) logger->error("Unable to read serial state for {}", portName);
		CloseHandle(handle);
		return false;
	}
	dcb.BaudRate = baudRate;
	dcb.ByteSize = 8;
	dcb.Parity = NOPARITY;
	dcb.StopBits = twoStopBits ? TWOSTOPBITS : ONESTOPBIT;
	dcb.fBinary = TRUE;
	dcb.fParity = FALSE;
	dcb.fOutxCtsFlow = FALSE;
	dcb.fOutxDsrFlow = FALSE;
	dcb.fDtrControl = DTR_CONTROL_DISABLE;
	dcb.fRtsControl = RTS_CONTROL_DISABLE;
	if (!SetCommState(handle, &dcb))
	{
		if (logger) logger->error("Unable to configure serial port {} at {} baud", portName, baudRate);
		CloseHandle(handle);
		return false;
	}

	// Blocking writes with a generous timeout: frames are small (a few
	// hundred bytes) and sent at most a few dozen times a second, so there is
	// no need for overlapped I/O here.
	COMMTIMEOUTS timeouts{};
	timeouts.WriteTotalTimeoutConstant = 1000;
	SetCommTimeouts(handle, &timeouts);

	m_handle = handle;
	return true;
#else
	int const fd = open(portName.c_str(), O_WRONLY | O_NOCTTY);
	if (fd < 0)
	{
		if (logger) logger->error("Unable to open serial port {}: {}", portName, strerror(errno));
		return false;
	}

	termios tty{};
	if (tcgetattr(fd, &tty) != 0)
	{
		if (logger) logger->error("Unable to read serial state for {}", portName);
		close(fd);
		return false;
	}

	cfmakeraw(&tty);
	tty.c_cflag |= (CLOCAL | CREAD);
	tty.c_cflag &= ~PARENB;
	tty.c_cflag &= ~CSIZE;
	tty.c_cflag |= CS8;
	if (twoStopBits)
	{
		tty.c_cflag |= CSTOPB;
	}
	else
	{
		tty.c_cflag &= ~CSTOPB;
	}

	if (tcsetattr(fd, TCSANOW, &tty) != 0 || !SetSerialSpeed(fd, baudRate))
	{
		if (logger) logger->error("Unable to configure serial port {} at {} baud", portName, baudRate);
		close(fd);
		return false;
	}

	m_fd = fd;
	return true;
#endif
}

void SerialSender::Close()
{
#ifdef _WIN32
	if (m_handle != nullptr)
	{
		CloseHandle(static_cast<HANDLE>(m_handle));
		m_handle = nullptr;
	}
#else
	if (m_fd >= 0)
	{
		close(m_fd);
		m_fd = -1;
	}
#endif
}

bool SerialSender::IsOpen() const
{
#ifdef _WIN32
	return m_handle != nullptr;
#else
	return m_fd >= 0;
#endif
}

bool SerialSender::Send(uint8_t const* data, std::size_t len)
{
#ifdef _WIN32
	if (m_handle == nullptr)
	{
		return false;
	}
	DWORD written{ 0 };
	return WriteFile(static_cast<HANDLE>(m_handle), data, static_cast<DWORD>(len), &written, nullptr)
		&& written == len;
#else
	if (m_fd < 0)
	{
		return false;
	}
	while (len > 0)
	{
		ssize_t const written = write(m_fd, data, len);
		if (written < 0 && errno == EINTR)
		{
			continue;
		}
		if (written <= 0)
		{
			return false;
		}
		data += written;
		len -= static_cast<std::size_t>(written);
	}
	return true;
#endif
}

void SerialSender::Drain()
{
	if (!IsOpen())
	{
		return;
	}
#ifdef _WIN32
	FlushFileBuffers(static_cast<HANDLE>(m_handle));
#else
	tcdrain(m_fd);
#endif
}

void SerialSender::SendBreak()
{
	if (!IsOpen())
	{
		return;
	}
	// DMX asks for at least 92us and 12us. Sleeping overshoots, which
	// receivers do not mind.
	auto const breakTime = std::chrono::microseconds(120);
	auto const markTime = std::chrono::microseconds(16);
#ifdef _WIN32
	SetCommBreak(static_cast<HANDLE>(m_handle));
	std::this_thread::sleep_for(breakTime);
	ClearCommBreak(static_cast<HANDLE>(m_handle));
#else
	ioctl(m_fd, TIOCSBRK);
	std::this_thread::sleep_for(breakTime);
	ioctl(m_fd, TIOCCBRK);
#endif
	std::this_thread::sleep_for(markTime);
}

std::vector<std::string> SerialSender::ListPorts()
{
	std::vector<std::string> ports;
#ifdef _WIN32
	char target[512];
	for (int number = 1; number <= 256; ++number)
	{
		std::string const name = "COM" + std::to_string(number);
		if (QueryDosDeviceA(name.c_str(), target, sizeof(target)) != 0)
		{
			ports.push_back(name);
		}
	}
#else
	namespace fs = std::filesystem;
	std::vector<std::string> named;
	std::error_code ec;
	for (fs::directory_iterator it("/dev/serial/by-id", ec), end; !ec && it != end; it.increment(ec))
	{
		ports.push_back(it->path().string());
		std::error_code linkError;
		named.push_back(fs::canonical(it->path(), linkError).string());
	}
	for (fs::directory_iterator it("/dev", ec), end; !ec && it != end; it.increment(ec))
	{
		std::string const path = it->path().string();
		// ttyS is left out: Linux lists dozens whether they exist or not. The
		// serial pins of a Pi have the alias serial0.
		bool const wanted = path.starts_with("/dev/ttyUSB") || path.starts_with("/dev/ttyACM") || path == "/dev/serial0";
		if (wanted && std::find(named.begin(), named.end(), path) == named.end())
		{
			ports.push_back(path);
		}
	}
	std::sort(ports.begin(), ports.end());
#endif
	return ports;
}
