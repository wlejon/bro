// Bluetooth LE on Linux: BlueZ over the system bus. A bus is one thread's, so
// a scan, a connection's requests and its notifications each have their own.

#include "platform/devices/unix_device.h"

#if BRO_HAVE_BRODBUS

#include "brodbus/bus.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <thread>

namespace bro::platform::devices {

namespace {

using brodbus::Bus;
using brodbus::Message;
using brodbus::PropertyValue;

constexpr const char* kBluez = "org.bluez";
constexpr const char* kProperties = "org.freedesktop.DBus.Properties";
constexpr const char* kAdapter = "org.bluez.Adapter1";
constexpr const char* kDevice = "org.bluez.Device1";

struct Interface {
    std::map<std::string, PropertyValue> values;
    std::map<uint16_t, Bytes> manufacturerData;
    std::map<std::string, Bytes> serviceData;

    std::string text(const char* key) const {
        const auto at = values.find(key);
        if (at == values.end()) return {};
        if (const auto* path = at->second.get_if<brodbus::ObjectPath>()) return path->path;
        return at->second.as_string();
    }
    bool flag(const char* key) const {
        const auto at = values.find(key);
        return at != values.end() && at->second.as_bool();
    }
    std::vector<std::string> list(const char* key) const {
        const auto at = values.find(key);
        return at == values.end() ? std::vector<std::string>{} : at->second.as_string_list();
    }
};
using Object = std::map<std::string, Interface>;   // by interface
using Objects = std::map<std::string, Object>;     // by path

// a{sv}
Interface readInterface(Message& m) {
    Interface out;
    if (m.enter_container('a', "{sv}") <= 0) return out;
    while (m.enter_container('e', "sv") > 0) {
        std::string key;
        m.read_string(&key);
        char type = 0;
        const char* contents = nullptr;
        m.peek_type(&type, &contents);
        const std::string held = contents ? contents : "";
        if (held == "a{qv}" || held == "a{sv}") {
            const bool numbers = held == "a{qv}";
            if (m.enter_container('v', held.c_str()) > 0) {
                if (m.enter_container('a', numbers ? "{qv}" : "{sv}") > 0) {
                    while (m.enter_container('e', numbers ? "qv" : "sv") > 0) {
                        uint16_t number = 0;
                        std::string name;
                        PropertyValue value;
                        numbers ? m.read_uint16(&number) : m.read_string(&name);
                        m.read_variant(&value);
                        if (numbers) out.manufacturerData[number] = value.as_byte_list();
                        else if (key == "ServiceData") out.serviceData[name] = value.as_byte_list();
                        m.exit_container();
                    }
                    m.exit_container();
                }
                m.exit_container();
            }
        } else {
            m.read_variant(&out.values[key]);
        }
        m.exit_container();
    }
    m.exit_container();
    return out;
}

Objects objects(Bus& bus) {
    Objects out;
    bus.call_method(kBluez, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", nullptr, [&out](Message& m) {
        if (m.enter_container('a', "{oa{sa{sv}}}") <= 0) return;
        while (m.enter_container('e', "oa{sa{sv}}") > 0) {
            std::string path;
            m.read_object_path(&path);
            Object& object = out[path];
            if (m.enter_container('a', "{sa{sv}}") > 0) {
                while (m.enter_container('e', "sa{sv}") > 0) {
                    std::string name;
                    m.read_string(&name);
                    object[name] = readInterface(m);
                    m.exit_container();
                }
                m.exit_container();
            }
            m.exit_container();
        }
        m.exit_container();
    });
    return out;
}

std::string poweredAdapter(const Objects& all) {
    for (const auto& [path, object] : all) {
        const auto at = object.find(kAdapter);
        if (at != object.end() && at->second.flag("Powered")) return path;
    }
    return {};
}

Failure bluezFailure(const std::string& error) {
    const auto says = [&error](const char* word) { return error.find(word) != std::string::npos; };
    if (says("NotPermitted") || says("NotAuthorized") || says("NotSupported"))
        return {"NotSupportedError", "the device refused the operation: " + error};
    return networkError("Bluetooth failed: " + error);
}

constexpr struct {
    const char* flag;
    uint32_t bit;
} kFlags[] = {
    {"broadcast", 0x01}, {"read", 0x02},     {"write-without-response", 0x04},      {"write", 0x08},
    {"notify", 0x10},    {"indicate", 0x20}, {"authenticated-signed-writes", 0x40}, {"extended-properties", 0x80},
    {"reliable-write", 0x100}, {"writable-auxiliaries", 0x200},
};

class LinuxBluetooth final : public Link {
public:
    LinuxBluetooth(std::unique_ptr<Bus> bus, std::string device, SinkPtr sink)
        : bus_(std::move(bus)), device_(std::move(device)), sink_(std::move(sink)), thread_([this] { listen(); }) {}
    ~LinuxBluetooth() override {
        stopping_ = true;
        thread_.join();
        bus_->call_method(kBluez, device_, kDevice, "Disconnect", nullptr, nullptr, nullptr, 5'000'000);
    }

    Reply run(const Request& r) override {
        if (r.op == Op::Discover) return discover();
        Reply reply;
        const auto at = attributes_.find(r.a);
        if (at == attributes_.end()) return failed("NetworkError", "there is no such attribute");
        const char* interface = at->second.characteristic ? "org.bluez.GattCharacteristic1" : "org.bluez.GattDescriptor1";
        const auto call = [&](const char* member, std::function<void(Message&)> build,
                              std::function<void(Message&)> parse) {
            std::string error;
            if (!bus_->call_method(kBluez, at->second.path, interface, member, std::move(build), std::move(parse), &error,
                                   30'000'000))
                reply.failure = bluezFailure(error);
        };
        switch (r.op) {
            case Op::ReadValue:
                call("ReadValue", [](Message& m) {
                    m.open_container('a', "{sv}");
                    m.close_container();
                }, [&reply](Message& m) { m.read_byte_list(&reply.bytes); });
                return reply;
            case Op::WriteValue:
                call("WriteValue", [&r](Message& m) {
                    m.append_byte_list(r.bytes);
                    m.open_container('a', "{sv}");
                    if (r.b != kWriteEither) {
                        m.open_container('e', "sv");
                        m.append_string("type");
                        m.append_variant(PropertyValue(r.b == kWriteWithResponse ? "request" : "command"));
                        m.close_container();
                    }
                    m.close_container();
                }, nullptr);
                return reply;
            case Op::Subscribe: call("StartNotify", nullptr, nullptr); return reply;
            case Op::Unsubscribe: call("StopNotify", nullptr, nullptr); return reply;
            default: return unsupported();
        }
    }

private:
    struct Attribute {
        std::string path;
        bool characteristic = false;
    };

    Reply discover() {
        Reply reply;
        if (!found_.empty()) {
            reply.text = found_;
            return reply;
        }
        const Objects all = objects(*bus_);
        std::map<uint32_t, Attribute> attributes;
        std::map<std::string, uint32_t> handles;
        uint32_t last = 0;
        std::vector<GattService> services;
        for (const auto& [path, object] : all) {
            const auto s = object.find("org.bluez.GattService1");
            if (s == object.end() || path.rfind(device_ + "/", 0) != 0) continue;
            GattService service;
            service.uuid = s->second.text("UUID");
            service.primary = s->second.flag("Primary");
            for (const auto& [below, inner] : all) {
                const auto c = inner.find("org.bluez.GattCharacteristic1");
                if (c == inner.end() || c->second.text("Service") != path) continue;
                GattCharacteristic item;
                item.handle = ++last;
                item.uuid = c->second.text("UUID");
                for (const std::string& flag : c->second.list("Flags"))
                    for (const auto& f : kFlags)
                        if (flag == f.flag) item.properties |= f.bit;
                attributes[item.handle] = {below, true};
                handles[below] = item.handle;
                for (const auto& [deeper, last_one] : all) {
                    const auto d = last_one.find("org.bluez.GattDescriptor1");
                    if (d == last_one.end() || d->second.text("Characteristic") != below) continue;
                    item.descriptors.push_back({++last, d->second.text("UUID"), {}});
                    attributes[last] = {deeper, false};
                }
                service.characteristics.push_back(std::move(item));
            }
            services.push_back(std::move(service));
        }
        attributes_ = std::move(attributes);
        {
            const std::lock_guard lock(mu_);
            handles_ = std::move(handles);
        }
        reply.text = found_ = gattJson(services);
        return reply;
    }

    void listen() {
        const std::unique_ptr<Bus> bus = Bus::open_system();
        if (!bus) return;
        const Bus::SignalCallback heard = [this](Message& m) {
            const std::string path = m.get_path();
            std::string interface;
            m.read_string(&interface);
            const Interface now = readInterface(m);
            if (interface == kDevice) {
                if (path == device_ && now.values.count("Connected") && !now.flag("Connected"))
                    sink_->lost(networkError("the device has disconnected"));
                return;
            }
            const auto value = now.values.find("Value");
            if (value == now.values.end()) return;
            uint32_t handle = 0;
            {
                const std::lock_guard lock(mu_);
                const auto at = handles_.find(path);
                if (at == handles_.end()) return;
                handle = at->second;
            }
            sink_->data(Packet{handle, value->second.as_byte_list()});
        };
        const brodbus::Slot slot =
            bus->add_match("type='signal',sender='org.bluez',interface='org.freedesktop.DBus.Properties',"
                           "member='PropertiesChanged',path_namespace='" + device_ + "'",
                           heard);
        while (!stopping_) {
            const int n = bus->process();
            if (n < 0) return;
            if (n == 0) bus->wait(100'000);
        }
    }

    const std::unique_ptr<Bus> bus_;
    const std::string device_;
    const SinkPtr sink_;
    std::map<uint32_t, Attribute> attributes_;
    std::string found_;
    std::mutex mu_;
    std::map<std::string, uint32_t> handles_;  // by path, under mu_
    std::atomic<bool> stopping_{false};
    std::thread thread_;
};

class LinuxScan final : public Scan {
public:
    LinuxScan(std::unique_ptr<Bus> bus, std::string adapter, std::function<void(DeviceInfo)> found)
        : bus_(std::move(bus)), adapter_(std::move(adapter)), found_(std::move(found)), thread_([this] { listen(); }) {}
    ~LinuxScan() override {
        stop_.set();
        thread_.join();
        bus_->call_method(kBluez, adapter_, kAdapter, "StopDiscovery", nullptr, nullptr);
    }

private:
    void listen() {
        std::map<std::string, std::string> told;
        do {
            for (const auto& [path, object] : objects(*bus_)) {
                const auto at = object.find(kDevice);
                // BlueZ remembers devices that are not there; one it hears has a strength.
                if (at == object.end() || !(at->second.values.count("RSSI") || at->second.flag("Connected"))) continue;
                DeviceInfo d;
                d.kind = Kind::Bluetooth;
                d.id = path;
                d.name = at->second.text("Name");
                d.services = at->second.list("UUIDs");
                d.manufacturerData = at->second.manufacturerData;
                d.serviceData = at->second.serviceData;
                std::string text = deviceJson(d);
                if (told[path] == text) continue;
                told[path] = std::move(text);
                const auto rssi = at->second.values.find("RSSI");
                if (rssi != at->second.values.end()) d.rssi = rssi->second.get_or<int16_t>(0);
                found_(std::move(d));
            }
        } while (!wait(500));
    }
    bool wait(int ms) const {
        pollfd p{stop_.fd(), POLLIN, 0};
        return ::poll(&p, 1, ms) > 0;
    }

    const std::unique_ptr<Bus> bus_;  // the thread's until it has ended
    const std::string adapter_;
    const std::function<void(DeviceInfo)> found_;
    const Flag stop_;
    std::thread thread_;
};

}  // namespace

bool bluetoothPresent() {
    const std::unique_ptr<Bus> bus = Bus::open_system();
    return bus && !poweredAdapter(objects(*bus)).empty();
}

std::unique_ptr<Scan> scanBluetooth(std::function<void(DeviceInfo)> found, Failure& why) {
    std::unique_ptr<Bus> bus = Bus::open_system();
    const std::string adapter = bus ? poweredAdapter(objects(*bus)) : std::string();
    if (adapter.empty()) {
        why = {"NotFoundError", "there is no Bluetooth adapter"};
        return nullptr;
    }
    bus->call_method(kBluez, adapter, kAdapter, "SetDiscoveryFilter", [](Message& m) {
        m.open_container('a', "{sv}");
        m.open_container('e', "sv");
        m.append_string("Transport");
        m.append_variant(PropertyValue("le"));
        m.close_container();
        m.close_container();
    }, nullptr);
    std::string error;
    if (!bus->call_method(kBluez, adapter, kAdapter, "StartDiscovery", nullptr, nullptr, &error)) {
        why = bluezFailure(error);
        return nullptr;
    }
    return std::make_unique<LinuxScan>(std::move(bus), adapter, std::move(found));
}

std::unique_ptr<Link> openBluetooth(const std::string& id, const SinkPtr& sink, Failure& why) {
    std::unique_ptr<Bus> bus = Bus::open_system();
    if (!bus || id.rfind("/org/bluez/", 0) != 0) {
        why = networkError("the device is not there");
        return nullptr;
    }
    std::string error;
    if (!bus->call_method(kBluez, id, kDevice, "Connect", nullptr, nullptr, &error, 30'000'000)) {
        why = bluezFailure(error);
        return nullptr;
    }
    // Its services are known a little after it has connected.
    const auto end = Clock::now() + std::chrono::seconds(20);
    for (bool resolved = false; !resolved;) {
        if (!bus->get_property_bool(kBluez, id, kDevice, "ServicesResolved", &resolved, &error) || Clock::now() > end) {
            why = networkError("the device's services could not be read");
            bus->call_method(kBluez, id, kDevice, "Disconnect", nullptr, nullptr);
            return nullptr;
        }
        if (!resolved) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return std::make_unique<LinuxBluetooth>(std::move(bus), id, sink);
}

}  // namespace bro::platform::devices

#else

namespace bro::platform::devices {

bool bluetoothPresent() { return false; }
std::unique_ptr<Scan> scanBluetooth(std::function<void(DeviceInfo)>, Failure& why) {
    why = {"NotFoundError", "this build has no Bluetooth"};
    return nullptr;
}
std::unique_ptr<Link> openBluetooth(const std::string&, const SinkPtr&, Failure& why) {
    why = {"NotSupportedError", "this build has no Bluetooth"};
    return nullptr;
}

}  // namespace bro::platform::devices

#endif
