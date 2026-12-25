// MIDI ports on Linux, by the ALSA sequencer. A build without ALSA has none.

#include "platform/devices/unix_device.h"

#ifdef BRO_HAVE_ALSA

#include <alsa/asoundlib.h>

#include <map>
#include <thread>

namespace bro::platform::devices {

namespace {

struct SeqClose {
    void operator()(snd_seq_t* s) const { snd_seq_close(s); }
};
using Seq = std::unique_ptr<snd_seq_t, SeqClose>;
struct CoderFree {
    void operator()(snd_midi_event_t* c) const { snd_midi_event_free(c); }
};
using Coder = std::unique_ptr<snd_midi_event_t, CoderFree>;

Seq openSeq(int direction, int mode) {
    snd_seq_t* s = nullptr;
    if (snd_seq_open(&s, "default", direction, mode) < 0) return nullptr;
    snd_seq_set_client_name(s, "bro");
    return Seq(s);
}

Coder makeCoder(size_t size) {
    snd_midi_event_t* c = nullptr;
    if (snd_midi_event_new(size, &c) < 0) return nullptr;
    snd_midi_event_no_status(c, 1);  // every message with its status byte
    return Coder(c);
}

// A long system exclusive message goes and comes in parts of this size.
constexpr size_t kPart = 256;

class AlsaIn final : public Link {
public:
    AlsaIn(Seq seq, Coder coder, SinkPtr sink)
        : seq_(std::move(seq)), coder_(std::move(coder)), sink_(std::move(sink)), thread_([this] { read(); }) {}
    ~AlsaIn() override {
        stop_.set();
        thread_.join();
    }
    Reply run(const Request&) override { return unsupported(); }

private:
    void read() {
        pollfd p{};
        if (snd_seq_poll_descriptors(seq_.get(), &p, 1, POLLIN) < 1) return;
        Bytes sysex;
        while (waitFor(p.fd, POLLIN, stop_) == Waited::Ready) {
            snd_seq_event_t* e = nullptr;
            for (int n; (n = snd_seq_event_input(seq_.get(), &e)) >= 0 || n == -ENOSPC;) {
                if (n < 0 || !e) continue;
                if (e->type == SND_SEQ_EVENT_PORT_UNSUBSCRIBED) {
                    sink_->lost(networkError("the device has been lost"));
                    return;
                }
                if (e->type == SND_SEQ_EVENT_SYSEX) {
                    const auto* data = static_cast<const uint8_t*>(e->data.ext.ptr);
                    sysex.insert(sysex.end(), data, data + e->data.ext.len);
                    if (!sysex.empty() && sysex.back() == 0xF7) sink_->data(Packet{0, std::exchange(sysex, {})});
                    else if (sysex.size() > (size_t{1} << 24)) sysex.clear();
                    continue;
                }
                uint8_t buf[16];
                const long size = snd_midi_event_decode(coder_.get(), buf, sizeof(buf), e);
                if (size > 0) sink_->data(Packet{0, Bytes(buf, buf + size)});
            }
        }
    }

    const Seq seq_;
    const Coder coder_;
    const SinkPtr sink_;
    const Flag stop_;
    std::thread thread_;
};

class AlsaOut final : public Link {
public:
    AlsaOut(Seq seq, Coder coder, int port) : seq_(std::move(seq)), coder_(std::move(coder)), port_(port) {}

    Reply run(const Request& r) override {
        if (r.op != Op::Write) return unsupported();
        snd_midi_event_reset_encode(coder_.get());
        for (size_t at = 0; at < r.bytes.size();) {
            snd_seq_event_t e;
            snd_seq_ev_clear(&e);
            const long taken = snd_midi_event_encode(coder_.get(), r.bytes.data() + at,
                                                     static_cast<long>(r.bytes.size() - at), &e);
            if (taken <= 0) return failed("NetworkError", "the message could not be sent");
            at += static_cast<size_t>(taken);
            if (e.type == SND_SEQ_EVENT_NONE) continue;
            snd_seq_ev_set_source(&e, static_cast<unsigned char>(port_));
            snd_seq_ev_set_subs(&e);
            snd_seq_ev_set_direct(&e);
            if (const int error = snd_seq_event_output_direct(seq_.get(), &e); error < 0)
                return failed("NetworkError", std::string("the message could not be sent: ") + snd_strerror(error));
        }
        return {};
    }

private:
    const Seq seq_;
    const Coder coder_;
    const int port_;
};

}  // namespace

std::vector<DeviceInfo> listMidi(bool outputs) {
    std::vector<DeviceInfo> out;
    const Seq seq = openSeq(SND_SEQ_OPEN_INPUT, 0);
    if (!seq) return out;
    const unsigned need = outputs ? SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE
                                  : SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ;
    std::map<std::string, int> seen;
    snd_seq_client_info_t* client = nullptr;
    snd_seq_port_info_t* port = nullptr;
    snd_seq_client_info_malloc(&client);
    snd_seq_port_info_malloc(&port);
    snd_seq_client_info_set_client(client, -1);
    while (snd_seq_query_next_client(seq.get(), client) >= 0) {
        const int number = snd_seq_client_info_get_client(client);
        if (number == SND_SEQ_CLIENT_SYSTEM || number == snd_seq_client_id(seq.get())) continue;
        const std::string owner = snd_seq_client_info_get_name(client);
        if (owner == "Midi Through") continue;
        snd_seq_port_info_set_client(port, number);
        snd_seq_port_info_set_port(port, -1);
        while (snd_seq_query_next_port(seq.get(), port) >= 0) {
            const unsigned can = snd_seq_port_info_get_capability(port);
            if ((can & need) != need || (can & SND_SEQ_PORT_CAP_NO_EXPORT)) continue;
            DeviceInfo d;
            d.kind = outputs ? Kind::MidiOut : Kind::MidiIn;
            d.name = snd_seq_port_info_get_name(port);
            d.manufacturer = owner;
            d.path = std::to_string(number) + ":" + std::to_string(snd_seq_port_info_get_port(port));
            d.id = std::string(kindName(d.kind)) + ":" + owner + ":" + d.name;
            if (const int n = seen[d.id]++) d.id += "#" + std::to_string(n + 1);
            out.push_back(std::move(d));
        }
    }
    snd_seq_port_info_free(port);
    snd_seq_client_info_free(client);
    return out;
}

std::unique_ptr<Link> openMidi(const DeviceInfo& device, const SinkPtr& sink, Failure& why) {
    const bool in = device.kind == Kind::MidiIn;
    const int client = std::stoi(device.path);
    const int port = std::stoi(device.path.substr(device.path.find(':') + 1));
    Seq seq = openSeq(in ? SND_SEQ_OPEN_INPUT : SND_SEQ_OPEN_OUTPUT, in ? SND_SEQ_NONBLOCK : 0);
    Coder coder = makeCoder(kPart);
    if (!seq || !coder) {
        why = networkError("the ALSA sequencer could not be opened");
        return nullptr;
    }
    const int own = snd_seq_create_simple_port(
        seq.get(), device.name.c_str(),
        (in ? SND_SEQ_PORT_CAP_WRITE : SND_SEQ_PORT_CAP_READ) | SND_SEQ_PORT_CAP_NO_EXPORT,
        SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    const int joined = own < 0 ? own
                       : in    ? snd_seq_connect_from(seq.get(), own, client, port)
                               : snd_seq_connect_to(seq.get(), own, client, port);
    if (joined < 0) {
        why = networkError(std::string("the port could not be opened: ") + snd_strerror(joined));
        return nullptr;
    }
    if (in) return std::make_unique<AlsaIn>(std::move(seq), std::move(coder), sink);
    return std::make_unique<AlsaOut>(std::move(seq), std::move(coder), own);
}

}  // namespace bro::platform::devices

#else

namespace bro::platform::devices {

std::vector<DeviceInfo> listMidi(bool) { return {}; }
std::unique_ptr<Link> openMidi(const DeviceInfo&, const SinkPtr&, Failure& why) {
    why = {"NotSupportedError", "this build has no MIDI"};
    return nullptr;
}

}  // namespace bro::platform::devices

#endif
