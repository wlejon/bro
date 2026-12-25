#include "platform/devices/loopback.h"

#include <algorithm>
#include <set>
#include <utility>

namespace bro::platform::devices {

class LoopbackLink final : public Link {
public:
    LoopbackLink(std::shared_ptr<Loopback> device, Kind kind, SinkPtr sink)
        : device_(std::move(device)), kind_(kind), sink_(std::move(sink)) {
        const std::lock_guard lock(device_->mu_);
        device_->links_.push_back(this);
    }
    ~LoopbackLink() override {
        {
            const std::lock_guard lock(device_->mu_);
            std::erase(device_->links_, this);
        }
        device_->tell_("close", {});
    }

    Reply run(const Request& r) override {
        if (!device_->plugged_) return failed("NetworkError", "the device has been unplugged");
        switch (kind_) {
            case Kind::Serial: return serial(r);
            case Kind::Hid: return hid(r);
            case Kind::MidiOut: return midi(r);
            case Kind::MidiIn: return unsupported();
            case Kind::Bluetooth: return gatt(r);
        }
        return unsupported();
    }

private:
    friend class Loopback;

    void tell(const char* what, uint32_t a, const Bytes& bytes) { device_->tell_(what, Packet{a, bytes}); }

    Reply serial(const Request& r) {
        switch (r.op) {
            case Op::Write:
                tell("write", 0, r.bytes);
                if (device_->setup_.echo) sink_->data(Packet{0, r.bytes});
                return {};
            case Op::Drain:
            case Op::Discard: return {};
            case Op::SetSignals: {
                out_ = (out_ & ~r.a) | (r.b & r.a);
                tell("signals", out_, {});
                return {};
            }
            case Op::GetSignals: {
                Reply reply;
                const std::lock_guard lock(device_->mu_);
                // Wired to itself: RTS to CTS, DTR to DSR and DCD.
                reply.number = device_->signalsSet_
                                   ? device_->signals_
                                   : ((out_ & kSignalRts) ? kSignalCts : 0u) |
                                         ((out_ & kSignalDtr) ? kSignalDsr | kSignalDcd : 0u);
                return reply;
            }
            default: return unsupported();
        }
    }

    Reply hid(const Request& r) {
        switch (r.op) {
            case Op::Output:
                tell("output", r.a, r.bytes);
                if (device_->setup_.echo) sink_->data(Packet{r.a, r.bytes});
                return {};
            case Op::Feature: {
                {
                    const std::lock_guard lock(device_->mu_);
                    device_->features_[r.a] = r.bytes;
                }
                tell("feature", r.a, r.bytes);
                return {};
            }
            case Op::GetFeature: {
                Reply reply;
                if (r.a) reply.bytes.push_back(static_cast<uint8_t>(r.a));
                const std::lock_guard lock(device_->mu_);
                const auto at = device_->features_.find(r.a);
                if (at != device_->features_.end())
                    reply.bytes.insert(reply.bytes.end(), at->second.begin(), at->second.end());
                return reply;
            }
            default: return unsupported();
        }
    }

    Reply midi(const Request& r) {
        if (r.op != Op::Write) return unsupported();
        tell("midi", 0, r.bytes);
        if (device_->setup_.echo)
            for (const SinkPtr& s : device_->listeners(Kind::MidiIn)) s->data(Packet{0, r.bytes});
        return {};
    }

    Reply gatt(const Request& r) {
        Reply reply;
        switch (r.op) {
            case Op::Discover: reply.text = gattJson(device_->setup_.services); return reply;
            case Op::ReadValue: {
                const std::lock_guard lock(device_->mu_);
                const auto at = device_->values_.find(r.a);
                if (at == device_->values_.end()) return failed("NetworkError", "there is no such attribute");
                reply.bytes = at->second;
                return reply;
            }
            case Op::WriteValue: {
                {
                    const std::lock_guard lock(device_->mu_);
                    const auto at = device_->values_.find(r.a);
                    if (at == device_->values_.end()) return failed("NetworkError", "there is no such attribute");
                    at->second = r.bytes;
                }
                tell("write", r.a, r.bytes);
                if (device_->setup_.echo)
                    for (const SinkPtr& s : device_->listeners(Kind::Bluetooth, r.a)) s->data(Packet{r.a, r.bytes});
                return reply;
            }
            case Op::Subscribe:
            case Op::Unsubscribe: {
                const bool on = r.op == Op::Subscribe;
                {
                    const std::lock_guard lock(device_->mu_);
                    if (on) subscribed_.insert(r.a);
                    else subscribed_.erase(r.a);
                }
                tell(on ? "subscribe" : "unsubscribe", r.a, {});
                return reply;
            }
            default: return unsupported();
        }
    }

    const std::shared_ptr<Loopback> device_;
    const Kind kind_;
    const SinkPtr sink_;
    std::set<uint32_t> subscribed_;       // under the device's lock
    uint32_t out_ = kSignalDtr | kSignalRts;  // as a port opens
};

Loopback::Loopback(uint32_t number, uint64_t client, LoopbackSetup setup, Tell tell)
    : client_(client), setup_(std::move(setup)), tell_(std::move(tell)) {
    std::vector<HidCollection> collections = parseHidDescriptor(setup_.descriptor.data(), setup_.descriptor.size());
    withholdProtected(collections);
    const std::string group = "loopback-" + std::to_string(number);
    for (const Kind kind : setup_.kinds) {
        DeviceInfo d;
        d.kind = kind;
        d.group = group;
        d.id = setup_.kinds.size() > 1 ? group + "-" + kindName(kind) : group;
        d.name = setup_.name;
        d.manufacturer = "bro";
        d.version = "1.0";
        d.vendorId = setup_.vendorId;
        d.productId = setup_.productId;
        d.owner = client;
        if (kind == Kind::Hid) d.collections = collections;
        if (kind == Kind::Bluetooth)
            for (const GattService& s : setup_.services) d.services.push_back(s.uuid);
        devices_.push_back(std::move(d));
    }
    for (const GattService& s : setup_.services) {
        for (const GattCharacteristic& c : s.characteristics) {
            values_[c.handle] = c.value;
            for (const GattDescriptor& d : c.descriptors) values_[d.handle] = d.value;
        }
    }
}

std::unique_ptr<Link> Loopback::open(const DeviceInfo& device, const SinkPtr& sink, Failure& why) {
    if (!plugged_) {
        why = networkError("the device is not plugged in");
        return nullptr;
    }
    auto link = std::make_unique<LoopbackLink>(shared_from_this(), device.kind, sink);
    tell_("open", {});
    return link;
}

std::vector<SinkPtr> Loopback::listeners(Kind kind, uint32_t characteristic) {
    std::vector<SinkPtr> out;
    const std::lock_guard lock(mu_);
    for (const LoopbackLink* l : links_)
        if (l->kind_ == kind && (kind != Kind::Bluetooth || l->subscribed_.count(characteristic)))
            out.push_back(l->sink_);
    return out;
}

bool Loopback::send(uint32_t a, const Bytes& bytes) {
    if (!plugged_) return false;
    bool heard = false;
    for (const DeviceInfo& d : devices_) {
        if (d.kind == Kind::MidiOut) continue;
        if (d.kind == Kind::Bluetooth) {
            const std::lock_guard lock(mu_);
            values_[a] = bytes;
        }
        for (const SinkPtr& s : listeners(d.kind, a)) {
            if (d.kind == Kind::MidiIn)
                eachMidiMessage(bytes, [&s](Bytes m) { s->data(Packet{0, std::move(m)}, false); });
            else
                s->data(Packet{a, bytes}, false);
            heard = true;
        }
    }
    return heard;
}

void Loopback::setSignals(uint32_t signals) {
    const std::lock_guard lock(mu_);
    signals_ = signals;
    signalsSet_ = true;
}

void Loopback::plug(bool in) {
    if (plugged_.exchange(in) == in || in) return;
    std::vector<SinkPtr> open;
    {
        const std::lock_guard lock(mu_);
        for (const LoopbackLink* l : links_) open.push_back(l->sink_);
    }
    for (const SinkPtr& s : open) s->lost(networkError("the device has been lost"));
}

}  // namespace bro::platform::devices
