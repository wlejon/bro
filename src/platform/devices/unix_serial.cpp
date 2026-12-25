// Serial ports by termios, on Linux and macOS.

#include "platform/devices/unix_device.h"

#include <sys/ioctl.h>
#include <termios.h>

#include <thread>

namespace bro::platform::devices {

namespace {

bool standardSpeed(uint32_t baud, speed_t& out) {
    static constexpr struct {
        uint32_t baud;
        speed_t speed;
    } kSpeeds[] = {
        {50, B50},         {75, B75},         {110, B110},       {134, B134},       {150, B150},
        {200, B200},       {300, B300},       {600, B600},       {1200, B1200},     {1800, B1800},
        {2400, B2400},     {4800, B4800},     {9600, B9600},     {19200, B19200},   {38400, B38400},
        {57600, B57600},   {115200, B115200}, {230400, B230400},
    };
    for (const auto& s : kSpeeds) {
        if (s.baud != baud) continue;
        out = s.speed;
        return true;
    }
    return false;
}

class UnixSerial final : public Link {
public:
    UnixSerial(Fd fd, bool parity, SinkPtr sink)
        : fd_(std::move(fd)), parity_(parity), sink_(std::move(sink)), reader_([this] { read(); }) {}
    ~UnixSerial() override {
        stop_.set();
        reader_.join();
        ::tcflush(fd_.get(), TCIOFLUSH);  // closing would wait for what was not sent
        ::ioctl(fd_.get(), TIOCNXCL);
    }

    void cancel() override { cancel_.set(); }
    void resume() override { cancel_.reset(); }

    Reply run(const Request& r) override {
        Reply reply;
        switch (r.op) {
            case Op::Write: reply.failure = writeAll(fd_.get(), r.bytes, cancel_); return reply;
            case Op::Drain:
                for (;;) {
                    int waiting = 0;
                    if (::ioctl(fd_.get(), TIOCOUTQ, &waiting) != 0) return error("the port could not be drained");
                    if (waiting == 0) return reply;
                    pollfd p{cancel_.fd(), POLLIN, 0};
                    if (::poll(&p, 1, 5) > 0) return failed("AbortError", "the operation was aborted");
                }
            case Op::Discard:
                ::tcflush(fd_.get(), r.a == 1 ? TCIFLUSH : r.a == 2 ? TCOFLUSH : TCIOFLUSH);
                return reply;
            case Op::SetSignals: {
                int on = 0, off = 0;
                if (r.a & kSignalDtr) ((r.b & kSignalDtr) ? on : off) |= TIOCM_DTR;
                if (r.a & kSignalRts) ((r.b & kSignalRts) ? on : off) |= TIOCM_RTS;
                if ((on && ::ioctl(fd_.get(), TIOCMBIS, &on) != 0) || (off && ::ioctl(fd_.get(), TIOCMBIC, &off) != 0) ||
                    ((r.a & kSignalBreak) && ::ioctl(fd_.get(), (r.b & kSignalBreak) ? TIOCSBRK : TIOCCBRK) != 0))
                    return error("the signals could not be set");
                return reply;
            }
            case Op::GetSignals: {
                int s = 0;
                if (::ioctl(fd_.get(), TIOCMGET, &s) != 0) return error("the signals could not be read");
                reply.number = ((s & TIOCM_CTS) ? kSignalCts : 0u) | ((s & TIOCM_DSR) ? kSignalDsr : 0u) |
                               ((s & TIOCM_CAR) ? kSignalDcd : 0u) | ((s & TIOCM_RNG) ? kSignalRi : 0u);
                return reply;
            }
            default: return unsupported();
        }
    }

private:
    static Reply error(const std::string& what) { return failed("NetworkError", systemError(what, errno)); }

    // The driver writes FF FF for a byte FF, FF 00 x for one that came
    // wrongly, and FF 00 00 for a break.
    void unmark(const uint8_t* data, size_t size) {
        Bytes good;
        const auto flush = [&] {
            const bool go = good.empty() || sink_->data(Packet{0, std::exchange(good, {})});
            return go;
        };
        for (size_t i = 0; i < size; ++i) {
            const uint8_t b = data[i];
            if (marks_ == 0) {
                if (b == 0xFF) marks_ = 1;
                else good.push_back(b);
            } else if (marks_ == 1) {
                marks_ = b == 0 ? 2 : 0;
                if (b != 0) good.push_back(0xFF);
            } else {
                marks_ = 0;
                if (!flush()) return;
                if (b == 0) sink_->trouble({"BreakError", "a break was received"});
                else if (parity_) sink_->trouble({"ParityError", "a byte's parity was wrong"});
                else sink_->trouble({"FramingError", "a byte was framed wrongly"});
            }
        }
        flush();
    }

    void read() {
        Bytes buf(16384);
        while (waitFor(fd_.get(), POLLIN, stop_) == Waited::Ready) {
            const ssize_t n = ::read(fd_.get(), buf.data(), buf.size());
            if (n > 0) {
                unmark(buf.data(), static_cast<size_t>(n));
            } else if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
                sink_->lost(networkError("the device has been lost"));
                return;
            }
        }
    }

    const Fd fd_;
    const bool parity_;
    const SinkPtr sink_;
    const Flag stop_, cancel_;
    int marks_ = 0;
    std::thread reader_;
};

}  // namespace

std::unique_ptr<Link> openSerial(const DeviceInfo& device, const OpenOptions& options, const SinkPtr& sink,
                                 Failure& why) {
    Fd fd(::open(device.path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC));
    if (!fd || ::ioctl(fd.get(), TIOCEXCL) != 0) {
        why = openFailure(errno);
        return nullptr;
    }
    termios t{};
    if (::tcgetattr(fd.get(), &t) != 0) {
        why = openFailure(errno);
        return nullptr;
    }
    ::cfmakeraw(&t);
    t.c_iflag &= static_cast<tcflag_t>(~(IGNBRK | IGNPAR | IXON | IXOFF));
    t.c_iflag |= PARMRK | INPCK;
    t.c_cflag |= CLOCAL | CREAD;
    t.c_cflag &= static_cast<tcflag_t>(~(CSIZE | CSTOPB | PARENB | PARODD | CRTSCTS));
    t.c_cflag |= options.dataBits == 7 ? CS7 : CS8;
    if (options.stopBits == 2) t.c_cflag |= CSTOPB;
    if (options.parity != 'n') t.c_cflag |= PARENB;
    if (options.parity == 'o') t.c_cflag |= PARODD;
    if (options.rtscts) t.c_cflag |= CRTSCTS;
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    speed_t speed = B9600;
    const bool standard = standardSpeed(options.baudRate, speed);
    ::cfsetispeed(&t, speed);
    ::cfsetospeed(&t, speed);
    if (::tcsetattr(fd.get(), TCSANOW, &t) != 0 || (!standard && !setOddSpeed(fd.get(), options.baudRate))) {
        why = networkError(systemError("the port does not take these settings", errno));
        return nullptr;
    }
    ::tcflush(fd.get(), TCIOFLUSH);
    return std::make_unique<UnixSerial>(std::move(fd), options.parity != 'n', sink);
}

}  // namespace bro::platform::devices
