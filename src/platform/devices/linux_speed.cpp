// Any speed a Linux port can make. Its header and <termios.h> declare the same
// names, so this is a file of its own.

#include <asm/termbits.h>

#include <cstdint>
#include <sys/ioctl.h>

namespace bro::platform::devices {

bool setOddSpeed(int fd, uint32_t baud) {
    termios2 t{};
    if (::ioctl(fd, TCGETS2, &t) != 0) return false;
    t.c_cflag &= ~static_cast<tcflag_t>(CBAUD | (CBAUD << IBSHIFT));
    t.c_cflag |= BOTHER | (BOTHER << IBSHIFT);
    t.c_ispeed = t.c_ospeed = baud;
    return ::ioctl(fd, TCSETS2, &t) == 0;
}

}  // namespace bro::platform::devices
