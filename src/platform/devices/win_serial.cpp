// Serial ports on Windows: overlapped I/O on a COM port.

#include "platform/devices/win_device.h"

#include "platform/desktop_platform.h"

#include <algorithm>
#include <thread>

namespace bro::platform::devices {

namespace {

int idAfter(const std::string& hardwareId, const char* tag) {
    const size_t at = hardwareId.find(tag);
    if (at == std::string::npos) return -1;
    const std::string digits = hardwareId.substr(at + 4, 4);
    if (digits.size() != 4 || digits.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return -1;
    return static_cast<int>(std::stoul(digits, nullptr, 16));
}

class WinSerial final : public Link {
public:
    WinSerial(Handle file, SinkPtr sink)
        : file_(std::move(file)), sink_(std::move(sink)), stop_(makeEvent()), cancel_(makeEvent()),
          reader_([this] { read(); }) {}
    ~WinSerial() override {
        SetEvent(stop_.get());
        reader_.join();
        PurgeComm(file_.get(), PURGE_TXABORT | PURGE_TXCLEAR);
    }

    void cancel() override { SetEvent(cancel_.get()); }
    void resume() override { ResetEvent(cancel_.get()); }

    Reply run(const Request& r) override {
        switch (r.op) {
            case Op::Write: return write(r.bytes);
            case Op::Drain: return drain();
            case Op::Discard:
                PurgeComm(file_.get(), ((r.a & 1) ? PURGE_RXCLEAR : 0u) | ((r.a & 2) ? PURGE_TXCLEAR : 0u));
                return {};
            case Op::SetSignals: {
                const auto set = [&](uint32_t which, DWORD on, DWORD off) {
                    return !(r.a & which) || EscapeCommFunction(file_.get(), (r.b & which) ? on : off);
                };
                if (set(kSignalDtr, SETDTR, CLRDTR) && set(kSignalRts, SETRTS, CLRRTS) &&
                    set(kSignalBreak, SETBREAK, CLRBREAK))
                    return {};
                return ioFailure("the signals could not be set", GetLastError(), false);
            }
            case Op::GetSignals: {
                DWORD s = 0;
                if (!GetCommModemStatus(file_.get(), &s))
                    return ioFailure("the signals could not be read", GetLastError(), false);
                Reply reply;
                reply.number = ((s & MS_CTS_ON) ? kSignalCts : 0u) | ((s & MS_DSR_ON) ? kSignalDsr : 0u) |
                               ((s & MS_RLSD_ON) ? kSignalDcd : 0u) | ((s & MS_RING_ON) ? kSignalRi : 0u);
                return reply;
            }
            default: return unsupported();
        }
    }

private:
    Reply write(const Bytes& bytes) {
        for (size_t at = 0; at < bytes.size();) {
            const DWORD size = static_cast<DWORD>(std::min<size_t>(bytes.size() - at, 1 << 20));
            DWORD moved = 0;
            const DWORD error = overlapped(file_.get(), cancel_.get(), moved, [&](OVERLAPPED* o) {
                return WriteFile(file_.get(), bytes.data() + at, size, nullptr, o);
            });
            if (error != ERROR_SUCCESS) return ioFailure("the port could not be written", error, isSet(cancel_.get()));
            if (moved == 0) return failed("NetworkError", "the port took nothing");
            at += moved;
        }
        return {};
    }

    Reply drain() {
        for (;;) {
            DWORD errors = 0;
            COMSTAT state{};
            if (!ClearCommError(file_.get(), &errors, &state))
                return ioFailure("the port could not be drained", GetLastError(), false);
            lineErrors(errors);
            if (state.cbOutQue == 0) return {};
            if (WaitForSingleObject(cancel_.get(), 5) == WAIT_OBJECT_0)
                return failed("AbortError", "the operation was aborted");
        }
    }

    void lineErrors(DWORD errors) {
        if (errors & CE_BREAK) sink_->trouble({"BreakError", "a break was received"});
        else if (errors & CE_FRAME) sink_->trouble({"FramingError", "a byte was framed wrongly"});
        else if (errors & CE_RXPARITY) sink_->trouble({"ParityError", "a byte's parity was wrong"});
        else if (errors & (CE_OVERRUN | CE_RXOVER)) sink_->trouble({"BufferOverrunError", "bytes were lost"});
    }

    void read() {
        Bytes buf(16384);
        while (!isSet(stop_.get())) {
            DWORD moved = 0;
            const DWORD error = overlapped(file_.get(), stop_.get(), moved, [&](OVERLAPPED* o) {
                return ReadFile(file_.get(), buf.data(), static_cast<DWORD>(buf.size()), nullptr, o);
            });
            if (isSet(stop_.get())) return;
            if (moved && !sink_->data(Packet{0, Bytes(buf.begin(), buf.begin() + moved)})) return;
            DWORD errors = 0;
            // A line error fails the read and the port goes on; without the
            // port this fails too.
            if (!ClearCommError(file_.get(), &errors, nullptr)) {
                sink_->lost(networkError("the device has been lost"));
                return;
            }
            lineErrors(errors);
            if (error != ERROR_SUCCESS && !errors && WaitForSingleObject(stop_.get(), 10) == WAIT_OBJECT_0) return;
        }
    }

    const Handle file_;
    const SinkPtr sink_;
    const Handle stop_, cancel_;
    std::thread reader_;
};

}  // namespace

std::vector<DeviceInfo> listSerial() {
    std::vector<DeviceInfo> out;
    for (DeviceInterface& i : deviceInterfaces(InterfaceClass::ComPort)) {
        DeviceInfo d;
        d.kind = Kind::Serial;
        d.id = i.instance.empty() ? i.path : i.instance;
        d.path = std::move(i.path);
        d.group = std::move(i.container);
        d.name = i.name.empty() ? "Serial port" : std::move(i.name);
        d.manufacturer = std::move(i.manufacturer);
        d.vendorId = idAfter(i.hardwareId, "VID_");
        d.productId = idAfter(i.hardwareId, "PID_");
        out.push_back(std::move(d));
    }
    return out;
}

std::unique_ptr<Link> openSerial(const DeviceInfo& device, const OpenOptions& options, const SinkPtr& sink,
                                 Failure& why) {
    Handle file(CreateFileW(desktop::utf8ToWide(device.path).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                            OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
    if (!file) {
        why = openFailure(GetLastError());
        return nullptr;
    }
    const DWORD room = static_cast<DWORD>(std::clamp<size_t>(options.bufferSize, 4096, 1 << 20));
    SetupComm(file.get(), room, room);

    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    GetCommState(file.get(), &dcb);
    dcb.BaudRate = options.baudRate;
    dcb.ByteSize = options.dataBits;
    dcb.StopBits = options.stopBits == 2 ? TWOSTOPBITS : ONESTOPBIT;
    dcb.Parity = options.parity == 'e' ? EVENPARITY : options.parity == 'o' ? ODDPARITY : NOPARITY;
    dcb.fBinary = TRUE;
    dcb.fParity = options.parity != 'n';
    dcb.fOutxCtsFlow = options.rtscts;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.fRtsControl = options.rtscts ? RTS_CONTROL_HANDSHAKE : RTS_CONTROL_ENABLE;
    dcb.fOutX = dcb.fInX = FALSE;
    dcb.fErrorChar = dcb.fNull = dcb.fAbortOnError = FALSE;
    if (!SetCommState(file.get(), &dcb)) {
        why = networkError(windowsError("the port does not take these settings", GetLastError()));
        return nullptr;
    }
    // A read ends as soon as there is anything, and each second.
    COMMTIMEOUTS times{MAXDWORD, MAXDWORD, 1000, 0, 0};
    if (!SetCommTimeouts(file.get(), &times)) {
        why = openFailure(GetLastError());
        return nullptr;
    }
    PurgeComm(file.get(), PURGE_RXCLEAR | PURGE_TXCLEAR);
    return std::make_unique<WinSerial>(std::move(file), sink);
}

}  // namespace bro::platform::devices
