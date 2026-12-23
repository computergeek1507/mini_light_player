// Sets any baud rate on Linux. On its own because the kernel's header for this
// cannot be included together with <termios.h>.
#ifdef __linux__

#include <asm/termbits.h>
#include <cstdint>
#include <sys/ioctl.h>

bool SetSerialSpeed(int fd, uint32_t baudRate)
{
	termios2 tty{};
	if (ioctl(fd, TCGETS2, &tty) != 0)
	{
		return false;
	}
	// The input speed follows the output speed when it is left at zero.
	tty.c_cflag &= ~(CBAUD | (CBAUD << IBSHIFT));
	tty.c_cflag |= BOTHER;
	tty.c_ispeed = baudRate;
	tty.c_ospeed = baudRate;
	return ioctl(fd, TCSETS2, &tty) == 0;
}

#endif
