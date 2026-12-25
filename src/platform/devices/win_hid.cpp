// HID devices on Windows. The system keeps the report descriptor to itself, so
// the collections are put together from what its parser says of each control:
// padding is not among them.

#include "platform/devices/win_device.h"

#include <hidsdi.h>

#include "platform/desktop_platform.h"

#include <algorithm>
#include <thread>

#pragma comment(lib, "hid.lib")

namespace bro::platform::devices {

namespace {

class Preparsed {
public:
    explicit Preparsed(HANDLE file) {
        if (!HidD_GetPreparsedData(file, &data_)) data_ = nullptr;
        if (data_ && HidP_GetCaps(data_, &caps) != HIDP_STATUS_SUCCESS) {
            HidD_FreePreparsedData(data_);
            data_ = nullptr;
        }
    }
    ~Preparsed() {
        if (data_) HidD_FreePreparsedData(data_);
    }
    Preparsed(const Preparsed&) = delete;
    Preparsed& operator=(const Preparsed&) = delete;
    PHIDP_PREPARSED_DATA get() const { return data_; }

    HIDP_CAPS caps{};

private:
    PHIDP_PREPARSED_DATA data_ = nullptr;
};

template <typename Caps>
void setUsages(HidItem& item, const Caps& c) {
    const uint32_t page = static_cast<uint32_t>(c.UsagePage) << 16;
    item.range = c.IsRange != 0;
    if (item.range) {
        item.usageMin = page | c.Range.UsageMin;
        item.usageMax = page | c.Range.UsageMax;
    } else {
        item.usages.push_back(page | c.NotRange.Usage);
    }
    item.flags = c.BitField;
}

struct Tree {
    std::vector<HidCollection> nodes;
    std::vector<USHORT> parents;

    void add(HIDP_REPORT_TYPE type, USHORT collection, uint8_t reportId, const HidItem& item) {
        for (size_t at = collection, deep = 0; at < nodes.size() && deep < 64; at = parents[at], ++deep) {
            HidCollection& c = nodes[at];
            std::vector<HidReport>& reports =
                type == HidP_Input ? c.input : type == HidP_Output ? c.output : c.feature;
            auto r = std::find_if(reports.begin(), reports.end(), [&](const HidReport& x) { return x.id == reportId; });
            if (r == reports.end()) {
                reports.push_back({reportId, {}});
                r = reports.end() - 1;
            }
            r->items.push_back(item);
            if (at == 0) break;
        }
    }
};

std::vector<HidCollection> collectionsOf(const Preparsed& p) {
    ULONG count = p.caps.NumberLinkCollectionNodes;
    std::vector<HIDP_LINK_COLLECTION_NODE> nodes(count);
    if (!count || HidP_GetLinkCollectionNodes(nodes.data(), &count, p.get()) != HIDP_STATUS_SUCCESS) return {};
    Tree tree;
    for (ULONG i = 0; i < count; ++i) {
        HidCollection c;
        c.page = nodes[i].LinkUsagePage;
        c.usage = nodes[i].LinkUsage;
        c.type = static_cast<uint8_t>(nodes[i].CollectionType);
        tree.nodes.push_back(std::move(c));
        tree.parents.push_back(nodes[i].Parent);
    }
    const auto controls = [&](HIDP_REPORT_TYPE type, USHORT buttons, USHORT values) {
        if (buttons) {
            std::vector<HIDP_BUTTON_CAPS> caps(buttons);
            if (HidP_GetButtonCaps(type, caps.data(), &buttons, p.get()) == HIDP_STATUS_SUCCESS) {
                for (USHORT i = 0; i < buttons; ++i) {
                    HidItem item;
                    setUsages(item, caps[i]);
                    const bool array = !(caps[i].BitField & 2);
                    item.size = array ? 8 : 1;
                    item.count = array ? std::max<uint32_t>(1, caps[i].ReportCount)
                                       : item.range ? item.usageMax - item.usageMin + 1 : 1;
                    item.logicalMax = array ? static_cast<int32_t>(item.usageMax & 0xFFFF) : 1;
                    tree.add(type, caps[i].LinkCollection, caps[i].ReportID, item);
                }
            }
        }
        if (values) {
            std::vector<HIDP_VALUE_CAPS> caps(values);
            if (HidP_GetValueCaps(type, caps.data(), &values, p.get()) == HIDP_STATUS_SUCCESS) {
                for (USHORT i = 0; i < values; ++i) {
                    const HIDP_VALUE_CAPS& c = caps[i];
                    HidItem item;
                    setUsages(item, c);
                    item.size = c.BitSize;
                    item.count = item.range ? item.usageMax - item.usageMin + 1 : c.ReportCount;
                    item.logicalMin = c.LogicalMin;
                    item.logicalMax = c.LogicalMax;
                    item.physicalMin = c.PhysicalMin;
                    item.physicalMax = c.PhysicalMax;
                    item.unit = c.Units;
                    item.unitExponent = static_cast<int>(c.UnitsExp & 0xF);
                    if (item.unitExponent > 7) item.unitExponent -= 16;
                    tree.add(type, c.LinkCollection, c.ReportID, item);
                }
            }
        }
    };
    controls(HidP_Input, p.caps.NumberInputButtonCaps, p.caps.NumberInputValueCaps);
    controls(HidP_Output, p.caps.NumberOutputButtonCaps, p.caps.NumberOutputValueCaps);
    controls(HidP_Feature, p.caps.NumberFeatureButtonCaps, p.caps.NumberFeatureValueCaps);

    // A collection comes after the one it is in.
    for (size_t i = tree.nodes.size(); i-- > 1;) {
        const size_t parent = tree.parents[i];
        if (parent >= i) continue;
        auto& children = tree.nodes[parent].children;
        children.insert(children.begin(), std::move(tree.nodes[i]));
    }
    std::vector<HidCollection> out;
    out.push_back(std::move(tree.nodes[0]));
    return out;
}

Handle openPath(const std::string& path, DWORD access) {
    return Handle(CreateFileW(desktop::utf8ToWide(path).c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, access ? FILE_FLAG_OVERLAPPED : 0, nullptr));
}

class WinHid final : public Link {
public:
    WinHid(Handle file, const HIDP_CAPS& caps, SinkPtr sink)
        : file_(std::move(file)), caps_(caps), sink_(std::move(sink)), stop_(makeEvent()), cancel_(makeEvent()) {
        HidD_SetNumInputBuffers(file_.get(), 256);
        if (caps_.InputReportByteLength) reader_ = std::thread([this] { read(); });
    }
    ~WinHid() override {
        SetEvent(stop_.get());
        if (reader_.joinable()) reader_.join();
    }

    void cancel() override { SetEvent(cancel_.get()); }
    void resume() override { ResetEvent(cancel_.get()); }

    Reply run(const Request& r) override {
        const auto report = [&r](size_t length) {
            Bytes b(1, static_cast<uint8_t>(r.a));
            b.insert(b.end(), r.bytes.begin(), r.bytes.end());
            b.resize(std::max(b.size(), length));
            return b;
        };
        switch (r.op) {
            case Op::Output: {
                Bytes b = report(caps_.OutputReportByteLength);
                DWORD moved = 0;
                const DWORD error = overlapped(file_.get(), cancel_.get(), moved, [&](OVERLAPPED* o) {
                    return WriteFile(file_.get(), b.data(), static_cast<DWORD>(b.size()), nullptr, o);
                });
                if (error == ERROR_SUCCESS) return {};
                return ioFailure("the report could not be sent", error, isSet(cancel_.get()));
            }
            case Op::Feature: {
                Bytes b = report(caps_.FeatureReportByteLength);
                if (HidD_SetFeature(file_.get(), b.data(), static_cast<ULONG>(b.size()))) return {};
                return ioFailure("the report could not be sent", GetLastError(), false);
            }
            case Op::GetFeature: {
                Reply reply;
                reply.bytes = report(caps_.FeatureReportByteLength);
                if (!HidD_GetFeature(file_.get(), reply.bytes.data(), static_cast<ULONG>(reply.bytes.size())))
                    return ioFailure("the report could not be read", GetLastError(), false);
                if (r.a == 0) reply.bytes.erase(reply.bytes.begin());
                return reply;
            }
            default: return unsupported();
        }
    }

private:
    void read() {
        Bytes buf(caps_.InputReportByteLength);
        for (;;) {
            DWORD moved = 0;
            const DWORD error = overlapped(file_.get(), stop_.get(), moved, [&](OVERLAPPED* o) {
                return ReadFile(file_.get(), buf.data(), static_cast<DWORD>(buf.size()), nullptr, o);
            });
            if (isSet(stop_.get())) return;
            if (error != ERROR_SUCCESS) {
                sink_->lost(networkError("the device has been lost"));
                return;
            }
            // The report's id is always first: 0 for a device that has none.
            if (moved && !sink_->data(Packet{buf[0], Bytes(buf.begin() + 1, buf.begin() + moved)})) return;
        }
    }

    const Handle file_;
    const HIDP_CAPS caps_;
    const SinkPtr sink_;
    const Handle stop_, cancel_;
    std::thread reader_;
};

}  // namespace

std::vector<DeviceInfo> listHid() {
    std::vector<DeviceInfo> out;
    for (DeviceInterface& i : deviceInterfaces(InterfaceClass::Hid)) {
        const Handle file = openPath(i.path, 0);  // asks nothing but what it is
        if (!file) continue;
        HIDD_ATTRIBUTES ids{};
        ids.Size = sizeof(ids);
        if (!HidD_GetAttributes(file.get(), &ids)) continue;
        const Preparsed parsed(file.get());
        if (!parsed.get()) continue;
        DeviceInfo d;
        d.kind = Kind::Hid;
        d.id = d.path = i.path;
        d.group = std::move(i.container);
        d.vendorId = ids.VendorID;
        d.productId = ids.ProductID;
        d.version = std::to_string(ids.VersionNumber);
        wchar_t text[128] = {};
        if (HidD_GetProductString(file.get(), text, sizeof(text) - sizeof(wchar_t))) d.name = desktop::wideToUtf8(text);
        if (d.name.empty()) d.name = std::move(i.name);
        d.collections = collectionsOf(parsed);
        out.push_back(std::move(d));
    }
    return out;
}

std::unique_ptr<Link> openHid(const DeviceInfo& device, const SinkPtr& sink, Failure& why) {
    Handle file = openPath(device.path, GENERIC_READ | GENERIC_WRITE);
    if (!file) file = openPath(device.path, GENERIC_READ);
    if (!file) {
        why = openFailure(GetLastError());
        return nullptr;
    }
    const Preparsed parsed(file.get());
    if (!parsed.get()) {
        why = openFailure(GetLastError());
        return nullptr;
    }
    return std::make_unique<WinHid>(std::move(file), parsed.caps, sink);
}

}  // namespace bro::platform::devices
