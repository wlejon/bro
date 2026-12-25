#include "bronze_host/host_devices.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "embed/embed_access.h"
#include "engine/app_permissions.h"
#include "engine/engine.h"
#include "engine/grant_store.h"
#include "platform/desktop_platform.h"
#include "platform/devices/devices.h"
#include "util/json_in.h"
#include "util/json_out.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

extern "C" void bro_devices_main();
extern "C" void bro_devices_ports_main();
extern "C" void bro_devices_midi_main();
extern "C" void bro_devices_bluetooth_main();

namespace bro::bronze_host {

namespace {

namespace dev = platform::devices;
using dev::Hub;

const char* capabilityOf(dev::Kind kind) {
    switch (kind) {
        case dev::Kind::Serial: return "serial";
        case dev::Kind::Hid: return "hid";
        case dev::Kind::MidiIn:
        case dev::Kind::MidiOut: return "midi";
        case dev::Kind::Bluetooth: break;
    }
    return "bluetooth";
}

// The Hub's number for a realm; 0 is no realm's there.
uint64_t client() { return currentCompartmentId() + 1; }

struct State {
    engine::Engine* pumped = nullptr;
    std::set<uint64_t> clients;
};
// The page's thread only.
State& state() {
    static auto* s = new State();
    return *s;
}

// ---- events to the scripts --------------------------------------------------

const char* wordFor(dev::Event::What what) {
    using What = dev::Event::What;
    switch (what) {
        case What::Reply: return "reply";
        case What::Data: return "data";
        case What::Trouble: return "trouble";
        case What::Lost: return "lost";
        case What::Added: return "added";
        case What::Removed: return "removed";
        case What::Found: return "found";
        case What::Loopback: break;
    }
    return "loopback";
}

// (what, target, number, text, bytes, age in ms, error's name, its message)
void deliver(const dev::Event& e) {
    const bool bytes = !e.packet.bytes.empty() || !e.reply.bytes.empty();
    const ev::Persistent what(ev::fromUtf8(wordFor(e.what)));
    const ev::Persistent text(ev::fromUtf8(e.reply.text));
    const ev::Persistent name(ev::fromUtf8(e.reply.failure.name));
    const ev::Persistent message(ev::fromUtf8(e.reply.failure.message));
    const ev::Persistent data(
        bytes ? makeUint8Array(e.packet.bytes.empty() ? e.reply.bytes : e.packet.bytes) : ev::null());
    const double number = e.what == dev::Event::What::Reply ? e.reply.number : e.packet.a;
    const double age = std::chrono::duration<double, std::milli>(dev::Clock::now() - e.packet.at).count();
    const Value args[] = {what.get(), ev::fromDouble(e.target), ev::fromDouble(number), text.get(),
                          data.get(), ev::fromDouble(age),      name.get(),             message.get()};
    callRealmHook("devices", args);
    if (ev::microtasksPending()) ev::drainMicrotasks();
}

// What a realm may no longer do ends, and a realm that is gone leaves nothing.
void revalidate() {
    State& s = state();
    for (auto it = s.clients.begin(); it != s.clients.end();) {
        const Compartment* c = compartmentById(*it - 1);
        if (c && !c->dying) {
            ++it;
            continue;
        }
        Hub::get().dropClient(*it);
        it = s.clients.erase(it);
    }
    for (size_t k = 0; k < dev::kKinds; ++k) {
        const auto kind = static_cast<dev::Kind>(k);
        for (const uint64_t id : Hub::get().clientsWith(kind)) {
            const Compartment* c = compartmentById(id - 1);
            if (!c) continue;
            const engine::AppPermissions& may = c->permissions ? *c->permissions : engine::processPermissions();
            if (!may.granted(capabilityOf(kind)))
                Hub::get().revoke(id, kind, {"NotAllowedError", "the permission to use the device was taken back"});
        }
    }
}

void pump() {
    if (state().clients.empty()) return;
    revalidate();
    for (dev::Event& e : Hub::get().take()) {
        Compartment* c = compartmentById(e.client - 1);
        if (!c || c->dying) continue;
        const auto held = std::make_shared<dev::Event>(std::move(e));  // it may be run later
        runEntry(c, EntryKind::Async, [held] { deliver(*held); });
    }
}

void hookEngine() {
    engine::Engine* eng = hostEngine();
    State& s = state();
    if (!eng || s.pumped == eng) return;
    s.pumped = eng;
    eng->addFramePump(&pump);
    eng->addShutdownHook([] {
        Hub::get().shutdown();
        state().clients.clear();
        state().pumped = nullptr;
    });
}

// ---- which devices the user gave each app ------------------------------------

// Beside the grant store, whose neighbours no app may write.
std::filesystem::path picksPath() {
    const std::string store = engine::grantStorePath();
    return store.empty() ? std::filesystem::path() : std::filesystem::path(
        std::u8string(store.begin(), store.end()) + u8".devices");
}

struct Picks {
    std::string install;  // what was installed when they were given
    std::vector<std::string> devices;
};

std::map<std::string, Picks> loadPicks() {
    std::map<std::string, Picks> out;
    std::ifstream in(picksPath(), std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    util::JsonValue v;
    if (text.empty() || !util::parseJson(text, v)) return out;
    for (const auto& [identity, app] : v.object) {
        Picks& p = out[identity];
        p.install = app.get("install").string;
        for (const util::JsonValue& d : app.get("devices").array)
            if (d.isString()) p.devices.push_back(d.string);
    }
    return out;
}

void savePicks(const std::map<std::string, Picks>& all) {
    const std::filesystem::path path = picksPath();
    if (path.empty()) return;
    util::JsonOut j;
    j.beginObject();
    for (const auto& [identity, p] : all) {
        if (p.devices.empty()) continue;
        j.key(identity).beginObject();
        j.key("install").string(p.install);
        j.key("devices").beginArray();
        for (const std::string& d : p.devices) j.string(d);
        j.endArray();
        j.endObject();
    }
    j.endObject();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::filesystem::path fresh = path;
    fresh += ".new";
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        out << j.take();
        if (!out.flush()) return;
    }
    std::filesystem::rename(fresh, path, ec);
    if (ec) std::filesystem::remove(fresh, ec);
}

// (): the ids this app was given in this and earlier runs.
Value picksCall(Value, std::span<const Value>) {
    const engine::AppPermissions& app = engine::appPermissions();
    Picks mine;
    if (!app.identity().empty()) {
        auto all = loadPicks();
        const auto at = all.find(app.identity());
        // Another program in its place starts with none, as with its grants.
        if (at != all.end() && at->second.install == app.installHash()) mine = std::move(at->second);
    }
    return hostArrayOf(mine.devices.size(), [&mine](size_t i) -> Value { return ev::fromUtf8(mine.devices[i]); });
}

// (id, given)
Value pickCall(Value, std::span<const Value> a) {
    const engine::AppPermissions& app = engine::appPermissions();
    const std::string id = ev::toUtf8(argAt(a, 0));
    if (app.identity().empty() || id.empty()) return ev::undefined();
    auto all = loadPicks();
    Picks& mine = all[app.identity()];
    if (mine.install != app.installHash()) mine = {app.installHash(), {}};
    std::erase(mine.devices, id);
    if (boolAt(a, 1)) mine.devices.push_back(id);
    savePicks(all);
    return ev::undefined();
}

// ---- the scripts' calls -------------------------------------------------------

dev::Kind kindAt(std::span<const Value> a, size_t i) {
    dev::Kind kind = dev::Kind::Serial;
    if (!dev::parseKind(ev::toUtf8(argAt(a, i)), kind)) ev::throwTypeError("devices: no such kind of device");
    return kind;
}

dev::Bytes bytesAt(std::span<const Value> a, size_t i) {
    const uint8_t* data = nullptr;
    size_t size = 0, each = 0;
    if (!bufferBytes(argAt(a, i), &data, &size, &each) || !data) return {};
    return dev::Bytes(data, data + size);
}

// (capability, what for): "" or why not. Asks the user when it is undecided.
Value permissionCall(Value, std::span<const Value> a) {
    const std::string cap = ev::toUtf8(argAt(a, 0)), what = ev::toUtf8(argAt(a, 1));
    return ev::fromUtf8(ev::refusalMessage(engine::appPermissions().use(cap, what)));
}

Value grantedCall(Value, std::span<const Value> a) {
    return ev::fromBool(engine::appPermissions().granted(ev::toUtf8(argAt(a, 0))));
}

// (request, kind)
Value listCall(Value, std::span<const Value> a) {
    Hub::get().list(client(), u32At(a, 0), kindAt(a, 1));
    return ev::undefined();
}

// (request, kind, id, baudRate, dataBits, stopBits, parity, rtscts, bufferSize): the connection
Value openCall(Value, std::span<const Value> a) {
    const dev::Kind kind = kindAt(a, 1);
    if (!engine::appPermissions().granted(capabilityOf(kind))) return ev::fromDouble(0);
    dev::OpenOptions o;
    if (kind == dev::Kind::Serial) {
        o.baudRate = u32At(a, 3);
        o.dataBits = static_cast<uint8_t>(u32At(a, 4));
        o.stopBits = static_cast<uint8_t>(u32At(a, 5));
        const std::string parity = ev::toUtf8(argAt(a, 6));
        o.parity = parity == "even" ? 'e' : parity == "odd" ? 'o' : 'n';
        o.rtscts = boolAt(a, 7);
        o.bufferSize = std::min<size_t>(u32At(a, 8), size_t{16} << 20);
    }
    return ev::fromDouble(Hub::get().open(client(), u32At(a, 0), kind, ev::toUtf8(argAt(a, 2)), o));
}

// (connection, request, op, a, b, bytes, delay in ms)
Value runCall(Value, std::span<const Value> a) {
    static constexpr struct {
        const char* name;
        dev::Op op;
    } kOps[] = {
        {"write", dev::Op::Write},           {"drain", dev::Op::Drain},
        {"discard", dev::Op::Discard},       {"setSignals", dev::Op::SetSignals},
        {"getSignals", dev::Op::GetSignals}, {"output", dev::Op::Output},
        {"feature", dev::Op::Feature},       {"getFeature", dev::Op::GetFeature},
        {"discover", dev::Op::Discover},     {"read", dev::Op::ReadValue},
        {"writeValue", dev::Op::WriteValue}, {"subscribe", dev::Op::Subscribe},
        {"unsubscribe", dev::Op::Unsubscribe},
    };
    const std::string name = ev::toUtf8(argAt(a, 2));
    const auto* at = std::find_if(std::begin(kOps), std::end(kOps), [&](const auto& o) { return name == o.name; });
    if (at == std::end(kOps)) ev::throwTypeError("devices: no such operation");
    dev::Request r;
    r.op = at->op;
    r.a = u32At(a, 3);
    r.b = u32At(a, 4);
    r.bytes = bytesAt(a, 5);
    Hub::get().run(client(), u32At(a, 0), u32At(a, 1), std::move(r), hasArg(a, 6) ? numAt(a, 6) : 0);
    return ev::undefined();
}

std::vector<dev::GattService> servicesOf(const util::JsonValue& v) {
    std::vector<dev::GattService> out;
    const auto bytes = [](const util::JsonValue& list) {
        dev::Bytes b;
        for (const util::JsonValue& n : list.array) b.push_back(static_cast<uint8_t>(static_cast<int>(n.number) & 0xFF));
        return b;
    };
    const auto number = [](const util::JsonValue& n) { return static_cast<uint32_t>(std::max(0.0, std::min(n.number, 4e9))); };
    for (const util::JsonValue& s : v.array) {
        dev::GattService service;
        service.uuid = s.get("uuid").string;
        for (const util::JsonValue& c : s.get("characteristics").array) {
            dev::GattCharacteristic item;
            item.handle = number(c.get("handle"));
            item.uuid = c.get("uuid").string;
            item.properties = number(c.get("properties"));
            item.value = bytes(c.get("value"));
            for (const util::JsonValue& d : c.get("descriptors").array)
                item.descriptors.push_back({number(d.get("handle")), d.get("uuid").string, bytes(d.get("value"))});
            service.characteristics.push_back(std::move(item));
        }
        out.push_back(std::move(service));
    }
    return out;
}

// (JSON, report descriptor): {number, ids}
Value makeLoopbackCall(Value, std::span<const Value> a) {
    util::JsonValue v;
    if (!util::parseJson(ev::toUtf8(argAt(a, 0)), v)) ev::throwTypeError("devices: a loopback's setup is needed");
    dev::LoopbackSetup setup;
    setup.name = v.get("name").string;
    for (const util::JsonValue& k : v.get("kinds").array) {
        dev::Kind kind;
        if (dev::parseKind(k.string, kind)) setup.kinds.push_back(kind);
    }
    setup.vendorId = static_cast<int>(v.get("vendorId").number);
    setup.productId = static_cast<int>(v.get("productId").number);
    setup.echo = v.get("echo").boolean;
    setup.descriptor = bytesAt(a, 1);
    setup.services = servicesOf(v.get("services"));
    std::vector<std::string> ids;
    const uint32_t number = Hub::get().makeLoopback(client(), std::move(setup), ids);
    ObjectBuilder out;
    out.set("number", static_cast<double>(number));
    out.set("ids", hostArrayOf(ids.size(), [&ids](size_t i) -> Value { return ev::fromUtf8(ids[i]); }));
    return out.get();
}

}  // namespace

void installDevicesModule() {
    hookEngine();
    state().clients.insert(client());
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    native.def("on", 1, [](Value, std::span<const Value> a) -> Value {
        setRealmHook("devices", argAt(a, 0));
        return ev::undefined();
    });
    native.def("reset", 0, [](Value, std::span<const Value>) -> Value {
        Hub::get().dropClient(client());
        return ev::undefined();
    });
    native.def("headless", 0, [](Value, std::span<const Value>) -> Value {
        return ev::fromBool(platform::desktop::isHeadless());
    });
    native.def("permission", 2, permissionCall);
    native.def("granted", 1, grantedCall);
    native.def("picks", 0, picksCall);
    native.def("pick", 2, pickCall);
    native.def("list", 2, listCall);
    native.def("available", 1, [](Value, std::span<const Value> a) -> Value {
        Hub::get().bluetoothAvailable(client(), u32At(a, 0));
        return ev::undefined();
    });
    native.def("scan", 1, [](Value, std::span<const Value> a) -> Value {
        Hub::get().startScan(client(), u32At(a, 0));
        return ev::undefined();
    });
    native.def("stopScan", 0, [](Value, std::span<const Value>) -> Value {
        Hub::get().stopScan(client());
        return ev::undefined();
    });
    native.def("watch", 1, [](Value, std::span<const Value> a) -> Value {
        Hub::get().watch(client(), kindAt(a, 0));
        return ev::undefined();
    });
    native.def("open", 9, openCall);
    native.def("run", 7, runCall);
    native.def("want", 1, [](Value, std::span<const Value> a) -> Value {
        Hub::get().want(client(), u32At(a, 0));
        return ev::undefined();
    });
    native.def("drop", 1, [](Value, std::span<const Value> a) -> Value {
        Hub::get().drop(client(), u32At(a, 0));
        return ev::undefined();
    });
    native.def("close", 2, [](Value, std::span<const Value> a) -> Value {
        Hub::get().close(client(), u32At(a, 0), u32At(a, 1));
        return ev::undefined();
    });
    native.def("loopback", 2, makeLoopbackCall);
    native.def("loopbackSend", 3, [](Value, std::span<const Value> a) -> Value {
        return ev::fromBool(Hub::get().loopbackSend(client(), u32At(a, 0), u32At(a, 1), bytesAt(a, 2)));
    });
    native.def("loopbackSignals", 2, [](Value, std::span<const Value> a) -> Value {
        Hub::get().loopbackSignals(client(), u32At(a, 0), u32At(a, 1));
        return ev::undefined();
    });
    native.def("loopbackPlug", 2, [](Value, std::span<const Value> a) -> Value {
        Hub::get().loopbackPlug(client(), u32At(a, 0), boolAt(a, 1));
        return ev::undefined();
    });
    native.def("loopbackRemove", 1, [](Value, std::span<const Value> a) -> Value {
        Hub::get().loopbackRemove(client(), u32At(a, 0));
        return ev::undefined();
    });

    // devices.js leaves what the other three share in __bro_devices_kit.
    ev::setProperty(global.get(), "__bro_devices", native.get());
    ev::runEntry(bro_devices_main);
    ev::deleteProperty(global.get(), "__bro_devices");
    ev::runEntry(bro_devices_ports_main);
    ev::runEntry(bro_devices_midi_main);
    ev::runEntry(bro_devices_bluetooth_main);
    ev::deleteProperty(global.get(), "__bro_devices_kit");
    for (const char* name :
         {"Serial", "SerialPort", "HID", "HIDDevice", "HIDConnectionEvent", "HIDInputReportEvent", "MIDIAccess",
          "MIDIPort", "MIDIInput", "MIDIOutput", "MIDIInputMap", "MIDIOutputMap", "MIDIMessageEvent",
          "MIDIConnectionEvent", "Bluetooth", "BluetoothUUID", "BluetoothDevice", "BluetoothRemoteGATTServer",
          "BluetoothRemoteGATTService", "BluetoothRemoteGATTCharacteristic", "BluetoothRemoteGATTDescriptor",
          "BluetoothCharacteristicProperties"})
        adoptGlobalProperty(name);
}

}  // namespace bro::bronze_host
