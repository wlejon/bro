// MIDI ports on macOS, by CoreMIDI.

#include "platform/devices/mac_device.h"

#include <CoreMIDI/CoreMIDI.h>

#include <algorithm>

namespace bro::platform::devices {

namespace {

std::string text(MIDIObjectRef object, CFStringRef key) {
    CFStringRef value = nullptr;
    if (MIDIObjectGetStringProperty(object, key, &value) != noErr) return {};
    const CfRef<CFStringRef> held(value);
    return cfText(value);
}

class Client {
public:
    explicit Client(std::function<void()> changed) {
        MIDIClientCreateWithBlock(CFSTR("bro"), &ref_, ^(const MIDINotification* n) {
          if (changed && n->messageID == kMIDIMsgSetupChanged) changed();
        });
    }
    ~Client() {
        if (ref_) MIDIClientDispose(ref_);  // and its ports
    }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    MIDIClientRef get() const { return ref_; }

private:
    MIDIClientRef ref_ = 0;
};

class MacMidiWatch final : public Watch {
public:
    explicit MacMidiWatch(std::function<void()> changed) : client_(std::move(changed)) {}

private:
    const Client client_;
};

// What a port's callbacks use, which may outlast the port by a moment.
struct Input {
    SinkPtr sink;
    Bytes sysex;

    void take(const uint8_t* data, size_t size) {
        Bytes rest;
        for (size_t i = 0; i < size; ++i) {
            const uint8_t b = data[i];
            if (b >= 0xF8) {
                sink->data(Packet{0, Bytes{b}});
                continue;
            }
            if (!sysex.empty()) {
                if (b < 0x80 || b == 0xF7) {
                    sysex.push_back(b);
                    if (b == 0xF7) sink->data(Packet{0, std::exchange(sysex, {})});
                    else if (sysex.size() > (size_t{1} << 24)) sysex.clear();
                    continue;
                }
                sysex.clear();  // cut off by another message
            }
            if (b == 0xF0) sysex.push_back(b);
            else rest.push_back(b);
        }
        eachMidiMessage(rest, [this](Bytes m) { sink->data(Packet{0, std::move(m)}); });
    }
};

class MacMidi final : public Link {
public:
    MacMidi(MIDIUniqueID id, MIDIEndpointRef endpoint, bool input, SinkPtr sink, Failure& why)
        : endpoint_(endpoint), client_([id, sink] {
              MIDIObjectRef object = 0;
              MIDIObjectType type = kMIDIObjectType_Other;
              if (MIDIObjectFindByUniqueID(id, &object, &type) != noErr) sink->lost(networkError("the device has been lost"));
          }) {
        OSStatus status = noErr;
        if (input) {
            const auto state = std::make_shared<Input>();
            state->sink = sink;
            status = MIDIInputPortCreateWithBlock(client_.get(), CFSTR("in"), &port_, ^(const MIDIPacketList* list, void*) {
              const MIDIPacket* p = &list->packet[0];
              for (UInt32 i = 0; i < list->numPackets; ++i, p = MIDIPacketNext(p)) state->take(p->data, p->length);
            });
            if (status == noErr) status = MIDIPortConnectSource(port_, endpoint_, nullptr);
        } else {
            status = MIDIOutputPortCreate(client_.get(), CFSTR("out"), &port_);
        }
        if (status != noErr) why = networkError("the port could not be opened: CoreMIDI error " + std::to_string(status));
    }

    Reply run(const Request& r) override {
        if (r.op != Op::Write) return unsupported();
        constexpr size_t kPart = 512;
        alignas(MIDIPacketList) uint8_t room[kPart + 128];
        for (size_t at = 0; at < r.bytes.size(); at += kPart) {
            auto* list = reinterpret_cast<MIDIPacketList*>(room);
            MIDIPacket* p = MIDIPacketListInit(list);
            p = MIDIPacketListAdd(list, sizeof(room), p, 0, std::min(kPart, r.bytes.size() - at), r.bytes.data() + at);
            if (!p || MIDISend(port_, endpoint_, list) != noErr)
                return failed("NetworkError", "the message could not be sent");
        }
        return {};
    }

private:
    const MIDIEndpointRef endpoint_;
    const Client client_;
    MIDIPortRef port_ = 0;
};

}  // namespace

std::vector<DeviceInfo> listMidi(bool outputs) {
    std::vector<DeviceInfo> out;
    const ItemCount count = outputs ? MIDIGetNumberOfDestinations() : MIDIGetNumberOfSources();
    for (ItemCount i = 0; i < count; ++i) {
        const MIDIEndpointRef e = outputs ? MIDIGetDestination(i) : MIDIGetSource(i);
        SInt32 id = 0, version = 0;
        if (!e || MIDIObjectGetIntegerProperty(e, kMIDIPropertyUniqueID, &id) != noErr) continue;
        DeviceInfo d;
        d.kind = outputs ? Kind::MidiOut : Kind::MidiIn;
        d.path = std::to_string(id);
        d.id = std::string(kindName(d.kind)) + ":" + d.path;
        d.name = text(e, kMIDIPropertyDisplayName);
        d.manufacturer = text(e, kMIDIPropertyManufacturer);
        if (MIDIObjectGetIntegerProperty(e, kMIDIPropertyDriverVersion, &version) == noErr)
            d.version = std::to_string(version);
        out.push_back(std::move(d));
    }
    return out;
}

std::unique_ptr<Link> openMidi(const DeviceInfo& device, const SinkPtr& sink, Failure& why) {
    const MIDIUniqueID id = std::stoi(device.path);
    MIDIObjectRef object = 0;
    MIDIObjectType type = kMIDIObjectType_Other;
    if (MIDIObjectFindByUniqueID(id, &object, &type) != noErr) {
        why = networkError("the port is not there");
        return nullptr;
    }
    auto link = std::make_unique<MacMidi>(id, object, device.kind == Kind::MidiIn, sink, why);
    if (why) return nullptr;
    return link;
}

std::unique_ptr<Watch> watchMidi(std::function<void()> changed) {
    return std::make_unique<MacMidiWatch>(std::move(changed));
}

}  // namespace bro::platform::devices
