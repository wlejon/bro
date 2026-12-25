// MIDI ports on Windows, by winmm. Input arrives as messages to a thread that
// does nothing else.

#include "platform/devices/win_device.h"

#include <mmsystem.h>

#include "platform/desktop_platform.h"

#include <array>
#include <map>
#include <thread>

#pragma comment(lib, "winmm.lib")

namespace bro::platform::devices {

namespace {

Failure midiFailure(MMRESULT r) {
    if (r == MMSYSERR_ALLOCATED) return networkError("the port is in use");
    if (r == MMSYSERR_BADDEVICEID || r == MMSYSERR_NODRIVER) return networkError("the port is not there");
    return networkError("the port failed: winmm error " + std::to_string(r));
}

// The bytes of a short message, by its status.
size_t shortSize(uint8_t status) {
    if (status >= 0xF8 || status == 0xF6) return 1;
    if (status == 0xF1 || status == 0xF3) return 2;
    if (status == 0xF2) return 3;
    const uint8_t high = status & 0xF0;
    return high == 0xC0 || high == 0xD0 ? 2 : 3;
}

class MidiIn final : public Link {
public:
    MidiIn(UINT port, SinkPtr sink, Failure& why) : sink_(std::move(sink)), ready_(makeEvent()) {
        thread_ = std::thread([this, port, &why] { listen(port, why); });
        WaitForSingleObject(ready_.get(), INFINITE);
    }
    ~MidiIn() override {
        PostThreadMessageW(GetThreadId(thread_.native_handle()), WM_QUIT, 0, 0);
        thread_.join();
    }
    Reply run(const Request&) override { return unsupported(); }

private:
    void listen(UINT port, Failure& why) {
        MSG msg;
        PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // makes the thread's queue
        HMIDIIN in = nullptr;
        const MMRESULT r = midiInOpen(&in, port, GetCurrentThreadId(), 0, CALLBACK_THREAD);
        std::array<MIDIHDR, 8> headers{};
        std::array<std::array<char, 4096>, 8> room;
        if (r == MMSYSERR_NOERROR) {
            for (size_t i = 0; i < headers.size(); ++i) {
                headers[i].lpData = room[i].data();
                headers[i].dwBufferLength = static_cast<DWORD>(room[i].size());
                midiInPrepareHeader(in, &headers[i], sizeof(MIDIHDR));
                midiInAddBuffer(in, &headers[i], sizeof(MIDIHDR));
            }
            midiInStart(in);
        } else {
            why = midiFailure(r);
        }
        SetEvent(ready_.get());
        if (r != MMSYSERR_NOERROR) return;

        Bytes sysex;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == MM_MIM_DATA) {
                const auto word = static_cast<uint32_t>(msg.lParam);
                const uint8_t b[3] = {static_cast<uint8_t>(word), static_cast<uint8_t>(word >> 8),
                                      static_cast<uint8_t>(word >> 16)};
                if (b[0] >= 0x80) sink_->data(Packet{0, Bytes(b, b + shortSize(b[0]))});
            } else if (msg.message == MM_MIM_LONGDATA) {
                auto* header = reinterpret_cast<MIDIHDR*>(msg.lParam);
                const auto* data = reinterpret_cast<const uint8_t*>(header->lpData);
                sysex.insert(sysex.end(), data, data + header->dwBytesRecorded);
                if (!sysex.empty() && sysex.back() == 0xF7) sink_->data(Packet{0, std::exchange(sysex, {})});
                else if (sysex.size() > (size_t{1} << 24)) sysex.clear();
                midiInAddBuffer(in, header, sizeof(MIDIHDR));
            } else if (msg.message == MM_MIM_CLOSE) {
                sink_->lost(networkError("the device has been lost"));
                break;
            }
        }
        midiInReset(in);
        for (MIDIHDR& h : headers) midiInUnprepareHeader(in, &h, sizeof(MIDIHDR));
        midiInClose(in);
    }

    const SinkPtr sink_;
    const Handle ready_;
    std::thread thread_;
};

class MidiOut final : public Link {
public:
    MidiOut(UINT port, Failure& why) : done_(makeEvent()), cancel_(makeEvent()) {
        const MMRESULT r =
            midiOutOpen(&out_, port, reinterpret_cast<DWORD_PTR>(done_.get()), 0, CALLBACK_EVENT);
        if (r == MMSYSERR_NOERROR) return;
        out_ = nullptr;
        why = midiFailure(r);
    }
    ~MidiOut() override {
        if (out_) midiOutClose(out_);
    }

    void cancel() override { SetEvent(cancel_.get()); }
    void resume() override { ResetEvent(cancel_.get()); }

    Reply run(const Request& r) override {
        if (r.op != Op::Write || r.bytes.empty()) return unsupported();
        MMRESULT result = MMSYSERR_NOERROR;
        if (r.bytes[0] != 0xF0 && r.bytes.size() <= 3) {
            DWORD word = 0;
            for (size_t i = 0; i < r.bytes.size(); ++i) word |= static_cast<DWORD>(r.bytes[i]) << (8 * i);
            result = midiOutShortMsg(out_, word);
        } else {
            Bytes bytes = r.bytes;
            MIDIHDR header{};
            header.lpData = reinterpret_cast<char*>(bytes.data());
            header.dwBufferLength = header.dwBytesRecorded = static_cast<DWORD>(bytes.size());
            result = midiOutPrepareHeader(out_, &header, sizeof(header));
            if (result == MMSYSERR_NOERROR) {
                result = midiOutLongMsg(out_, &header, sizeof(header));
                if (result == MMSYSERR_NOERROR && !wait(header)) midiOutReset(out_);
                // The driver may have it a moment longer.
                while (midiOutUnprepareHeader(out_, &header, sizeof(header)) == MIDIERR_STILLPLAYING) Sleep(1);
            }
        }
        if (result == MMSYSERR_NOERROR) return {};
        Reply reply;
        reply.failure = midiFailure(result);
        return reply;
    }

private:
    bool wait(const volatile MIDIHDR& header) {
        const HANDLE waits[2] = {done_.get(), cancel_.get()};
        while (!(header.dwFlags & MHDR_DONE)) {
            if (WaitForMultipleObjects(2, waits, FALSE, 50) == WAIT_OBJECT_0 + 1) return false;
            ResetEvent(done_.get());
        }
        return true;
    }

    HMIDIOUT out_ = nullptr;
    const Handle done_, cancel_;
};

}  // namespace

std::vector<DeviceInfo> listMidi(bool outputs) {
    std::vector<DeviceInfo> out;
    std::map<std::string, int> seen;
    const UINT count = outputs ? midiOutGetNumDevs() : midiInGetNumDevs();
    for (UINT i = 0; i < count; ++i) {
        DeviceInfo d;
        d.kind = outputs ? Kind::MidiOut : Kind::MidiIn;
        WORD maker = 0, product = 0;
        MMVERSION version = 0;
        if (outputs) {
            MIDIOUTCAPSW caps{};
            if (midiOutGetDevCapsW(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR) continue;
            d.name = desktop::wideToUtf8(caps.szPname);
            maker = caps.wMid, product = caps.wPid, version = caps.vDriverVersion;
        } else {
            MIDIINCAPSW caps{};
            if (midiInGetDevCapsW(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR) continue;
            d.name = desktop::wideToUtf8(caps.szPname);
            maker = caps.wMid, product = caps.wPid, version = caps.vDriverVersion;
        }
        d.version = std::to_string(version >> 8) + "." + std::to_string(version & 0xFF);
        d.path = std::to_string(i);
        d.id = std::string(kindName(d.kind)) + ":" + hex(maker, 4) + ":" + hex(product, 4) + ":" + d.name;
        if (const int n = seen[d.id]++) d.id += "#" + std::to_string(n + 1);
        out.push_back(std::move(d));
    }
    return out;
}

std::unique_ptr<Link> openMidi(const DeviceInfo& device, const SinkPtr& sink, Failure& why) {
    const UINT port = static_cast<UINT>(std::stoul(device.path));
    std::unique_ptr<Link> link;
    if (device.kind == Kind::MidiIn) link = std::make_unique<MidiIn>(port, sink, why);
    else link = std::make_unique<MidiOut>(port, why);
    if (why) return nullptr;
    return link;
}

}  // namespace bro::platform::devices
