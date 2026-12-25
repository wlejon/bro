// HID report descriptors (HID 1.11, 6.2.2), what of a device is withheld from
// programs, and devices as the JSON the host layer hands its scripts.

#include "platform/devices/backend.h"
#include "util/json_out.h"

#include <algorithm>
#include <utility>

namespace bro::platform::devices {

namespace {

constexpr const char* kKindNames[kKinds] = {"serial", "hid", "midi-in", "midi-out", "bluetooth"};

struct Globals {
    uint32_t page = 0, size = 0, count = 0, unit = 0;
    int32_t logicalMin = 0, logicalMax = 0, physicalMin = 0, physicalMax = 0;
    int unitExponent = 0;
    uint8_t reportId = 0;
};
struct Locals {
    std::vector<uint32_t> usages;
    uint32_t min = 0, max = 0;
    bool hasMin = false, hasMax = false;
};

int32_t signedValue(uint32_t v, size_t size) {
    if (size == 1) return static_cast<int8_t>(v);
    if (size == 2) return static_cast<int16_t>(v);
    return static_cast<int32_t>(v);
}

void addItem(std::vector<HidReport>& reports, uint8_t id, const HidItem& item) {
    auto at = std::find_if(reports.begin(), reports.end(), [id](const HidReport& r) { return r.id == id; });
    if (at == reports.end()) {
        reports.push_back({id, {}});
        at = reports.end() - 1;
    }
    at->items.push_back(item);
}

bool isProtected(uint16_t page, uint16_t usage) {
    if (page == 0x07 || page == 0xF1D0) return true;  // keyboard, FIDO
    if (page != 0x01) return false;
    return usage == 0x01 || usage == 0x02 || usage == 0x06 || usage == 0x07 ||  // pointer, mouse, keyboard, keypad
           (usage >= 0x80 && usage <= 0xB7);                                    // system controls
}

int nibble(uint32_t unit, int index) {
    const int n = static_cast<int>((unit >> (4 * index)) & 0xF);
    return n > 7 ? n - 16 : n;
}

const char* unitSystem(uint32_t unit) {
    switch (unit & 0xF) {
        case 0x0: return "none";
        case 0x1: return "si-linear";
        case 0x2: return "si-rotation";
        case 0x3: return "english-linear";
        case 0x4: return "english-rotation";
        case 0xF: return "vendor-defined";
        default: return "reserved";
    }
}

void writeReports(util::JsonOut& j, const char* key, const std::vector<HidReport>& reports) {
    j.key(key).beginArray();
    for (const HidReport& r : reports) {
        j.beginObject();
        j.key("reportId").integer(r.id);
        j.key("items").beginArray();
        for (const HidItem& i : r.items) {
            const auto bit = [&i](int n) { return ((i.flags >> n) & 1u) != 0; };
            j.beginObject();
            j.key("isAbsolute").boolean(!bit(2));
            j.key("isArray").boolean(!bit(1));
            j.key("isBufferedBytes").boolean(bit(8));
            j.key("isConstant").boolean(bit(0));
            j.key("isLinear").boolean(!bit(4));
            j.key("isRange").boolean(i.range);
            j.key("isVolatile").boolean(bit(7));
            j.key("hasNull").boolean(bit(6));
            j.key("hasPreferredState").boolean(!bit(5));
            j.key("wrap").boolean(bit(3));
            if (i.range) {
                j.key("usageMinimum").integer(i.usageMin);
                j.key("usageMaximum").integer(i.usageMax);
            } else {
                j.key("usages").beginArray();
                for (const uint32_t u : i.usages) j.integer(u);
                j.endArray();
            }
            j.key("reportSize").integer(i.size);
            j.key("reportCount").integer(i.count);
            j.key("unitExponent").integer(i.unitExponent);
            j.key("unitSystem").string(unitSystem(i.unit));
            j.key("unitFactorLengthExponent").integer(nibble(i.unit, 1));
            j.key("unitFactorMassExponent").integer(nibble(i.unit, 2));
            j.key("unitFactorTimeExponent").integer(nibble(i.unit, 3));
            j.key("unitFactorTemperatureExponent").integer(nibble(i.unit, 4));
            j.key("unitFactorCurrentExponent").integer(nibble(i.unit, 5));
            j.key("unitFactorLuminousIntensityExponent").integer(nibble(i.unit, 6));
            j.key("logicalMinimum").integer(i.logicalMin);
            j.key("logicalMaximum").integer(i.logicalMax);
            j.key("physicalMinimum").integer(i.physicalMin);
            j.key("physicalMaximum").integer(i.physicalMax);
            j.key("strings").beginArray().endArray();
            j.endObject();
        }
        j.endArray();
        j.endObject();
    }
    j.endArray();
}

void writeCollections(util::JsonOut& j, const char* key, const std::vector<HidCollection>& collections) {
    j.key(key).beginArray();
    for (const HidCollection& c : collections) {
        j.beginObject();
        j.key("usagePage").integer(c.page);
        j.key("usage").integer(c.usage);
        j.key("type").integer(c.type);
        writeCollections(j, "children", c.children);
        writeReports(j, "inputReports", c.input);
        writeReports(j, "outputReports", c.output);
        writeReports(j, "featureReports", c.feature);
        j.endObject();
    }
    j.endArray();
}

void writeBytes(util::JsonOut& j, const Bytes& bytes) {
    j.beginArray();
    for (const uint8_t b : bytes) j.integer(b);
    j.endArray();
}

void writeDevice(util::JsonOut& j, const DeviceInfo& d) {
    j.beginObject();
    j.key("kind").string(kindName(d.kind));
    j.key("id").string(d.id);
    j.key("group").string(d.group.empty() ? d.id : d.group);
    j.key("name").string(d.name);
    j.key("manufacturer").string(d.manufacturer);
    j.key("version").string(d.version);
    j.key("vendorId").integer(d.vendorId);
    j.key("productId").integer(d.productId);
    j.key("loopback").boolean(d.owner != 0);
    if (d.kind == Kind::Hid) writeCollections(j, "collections", d.collections);
    if (d.kind == Kind::Bluetooth) {
        j.key("services").beginArray();
        for (const std::string& s : d.services) j.string(s);
        j.endArray();
        j.key("manufacturerData").beginArray();
        for (const auto& [company, bytes] : d.manufacturerData) {
            j.beginArray().integer(company);
            writeBytes(j, bytes);
            j.endArray();
        }
        j.endArray();
        j.key("serviceData").beginArray();
        for (const auto& [uuid, bytes] : d.serviceData) {
            j.beginArray().string(uuid);
            writeBytes(j, bytes);
            j.endArray();
        }
        j.endArray();
        j.key("rssi").integer(d.rssi);
    }
    j.endObject();
}

}  // namespace

const char* kindName(Kind kind) { return kKindNames[static_cast<size_t>(kind)]; }

bool parseKind(std::string_view name, Kind& out) {
    for (size_t i = 0; i < kKinds; ++i) {
        if (name != kKindNames[i]) continue;
        out = static_cast<Kind>(i);
        return true;
    }
    return false;
}

std::string deviceJson(const DeviceInfo& device) {
    util::JsonOut j;
    writeDevice(j, device);
    return j.take();
}

std::string devicesJson(const std::vector<DeviceInfo>& devices) {
    util::JsonOut j;
    j.beginArray();
    for (const DeviceInfo& d : devices) writeDevice(j, d);
    j.endArray();
    return j.take();
}

std::string gattJson(const std::vector<GattService>& services) {
    util::JsonOut j;
    j.beginArray();
    for (const GattService& s : services) {
        j.beginObject();
        j.key("uuid").string(s.uuid);
        j.key("isPrimary").boolean(s.primary);
        j.key("characteristics").beginArray();
        for (const GattCharacteristic& c : s.characteristics) {
            j.beginObject();
            j.key("handle").integer(c.handle);
            j.key("uuid").string(c.uuid);
            j.key("properties").integer(c.properties);
            j.key("descriptors").beginArray();
            for (const GattDescriptor& d : c.descriptors) {
                j.beginObject();
                j.key("handle").integer(d.handle);
                j.key("uuid").string(d.uuid);
                j.endObject();
            }
            j.endArray();
            j.endObject();
        }
        j.endArray();
        j.endObject();
    }
    j.endArray();
    return j.take();
}

std::vector<HidCollection> parseHidDescriptor(const uint8_t* data, size_t size) {
    constexpr size_t kDeepest = 64, kMostUsages = 1024;
    std::vector<HidCollection> out, open;
    std::vector<Globals> pushed;
    Globals g;
    Locals l;
    const auto end = [&out, &open] {
        HidCollection done = std::move(open.back());
        open.pop_back();
        (open.empty() ? out : open.back().children).push_back(std::move(done));
    };
    for (size_t i = 0; i < size;) {
        const uint8_t prefix = data[i++];
        if (prefix == 0xFE) {  // a long item: its size, its tag, its data
            if (i >= size) break;
            i += 2 + static_cast<size_t>(data[i]);
            continue;
        }
        const size_t bytes = (prefix & 3) == 3 ? 4 : (prefix & 3);
        if (i + bytes > size) break;
        uint32_t v = 0;
        for (size_t b = 0; b < bytes; ++b) v |= static_cast<uint32_t>(data[i + b]) << (8 * b);
        i += bytes;
        const int32_t s = signedValue(v, bytes);
        const uint32_t usage = bytes == 4 ? v : (g.page << 16 | v);
        switch (prefix & 0xFC) {
            // Main
            case 0x80: case 0x90: case 0xB0: {
                HidItem item;
                item.flags = v;
                item.range = l.hasMin && l.hasMax;
                item.usages = l.usages;
                item.usageMin = l.min;
                item.usageMax = l.max;
                item.size = g.size;
                item.count = g.count;
                item.logicalMin = g.logicalMin;
                item.logicalMax = g.logicalMax;
                item.physicalMin = g.physicalMin;
                item.physicalMax = g.physicalMax;
                item.unit = g.unit;
                item.unitExponent = g.unitExponent;
                const uint8_t tag = prefix & 0xFC;
                // Each collection around it holds the report too.
                for (HidCollection& c : open)
                    addItem(tag == 0x80 ? c.input : tag == 0x90 ? c.output : c.feature, g.reportId, item);
                l = Locals{};
                break;
            }
            case 0xA0: {
                if (open.size() >= kDeepest) return out;
                HidCollection c;
                const uint32_t u = l.usages.empty() ? l.min : l.usages.front();
                c.page = static_cast<uint16_t>(u >> 16);
                c.usage = static_cast<uint16_t>(u);
                c.type = static_cast<uint8_t>(v);
                open.push_back(std::move(c));
                l = Locals{};
                break;
            }
            case 0xC0:
                if (!open.empty()) end();
                l = Locals{};
                break;
            // Global
            case 0x04: g.page = v & 0xFFFF; break;
            case 0x14: g.logicalMin = s; break;
            // A maximum below a minimum that is not negative is an unsigned one.
            case 0x24: g.logicalMax = g.logicalMin >= 0 && s < 0 ? static_cast<int32_t>(v) : s; break;
            case 0x34: g.physicalMin = s; break;
            case 0x44: g.physicalMax = g.physicalMin >= 0 && s < 0 ? static_cast<int32_t>(v) : s; break;
            case 0x54: g.unitExponent = nibble(v, 0); break;
            case 0x64: g.unit = v; break;
            case 0x74: g.size = v; break;
            case 0x84: g.reportId = static_cast<uint8_t>(v); break;
            case 0x94: g.count = v; break;
            case 0xA4: if (pushed.size() < kDeepest) pushed.push_back(g); break;
            case 0xB4:
                if (!pushed.empty()) {
                    g = pushed.back();
                    pushed.pop_back();
                }
                break;
            // Local
            case 0x08: if (l.usages.size() < kMostUsages) l.usages.push_back(usage); break;
            case 0x18: l.min = usage; l.hasMin = true; break;
            case 0x28: l.max = usage; l.hasMax = true; break;
            default: break;
        }
    }
    while (!open.empty()) end();
    return out;
}

void withholdProtected(std::vector<HidCollection>& collections) {
    std::erase_if(collections, [](const HidCollection& c) { return isProtected(c.page, c.usage); });
}

HidReports hidReports(const std::vector<HidCollection>& collections) {
    HidReports r;
    for (const HidCollection& c : collections) {
        for (const HidReport& p : c.input) r.input.set(p.id);
        for (const HidReport& p : c.output) r.output.set(p.id);
        for (const HidReport& p : c.feature) r.feature.set(p.id);
    }
    const std::bitset<256> all = r.input | r.output | r.feature;
    r.numbered = all.any() && !all.test(0);
    return r;
}

}  // namespace bro::platform::devices
