// Bluetooth LE on Windows, by C++/WinRT. A device's id is its address and
// whether that is a random one: connecting needs both.

#include "platform/devices/win_device.h"

#include <objbase.h>

#include <winrt/Windows.Devices.Bluetooth.Advertisement.h>
#include <winrt/Windows.Devices.Bluetooth.GenericAttributeProfile.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <stdexcept>

#pragma comment(lib, "windowsapp")

namespace bro::platform::devices {

namespace {

namespace bt = winrt::Windows::Devices::Bluetooth;
namespace adv = winrt::Windows::Devices::Bluetooth::Advertisement;
namespace gatt = winrt::Windows::Devices::Bluetooth::GenericAttributeProfile;
namespace streams = winrt::Windows::Storage::Streams;

// Every thread that joins no apartment is then in the multithreaded one.
void useWinRt() {
    static const bool once = [] {
        CO_MTA_USAGE_COOKIE cookie = nullptr;
        return SUCCEEDED(CoIncrementMTAUsage(&cookie));
    }();
    (void)once;
}

std::string uuidText(const winrt::guid& g) {
    std::string s = hex(g.Data1, 8) + "-" + hex(g.Data2, 4) + "-" + hex(g.Data3, 4) + "-" + hex(g.Data4[0], 2) +
                    hex(g.Data4[1], 2) + "-";
    for (int i = 2; i < 8; ++i) s += hex(g.Data4[i], 2);
    return s;
}

Bytes bytesOf(const streams::IBuffer& buffer) {
    if (!buffer) return {};
    Bytes out(buffer.Length());
    if (!out.empty()) streams::DataReader::FromBuffer(buffer).ReadBytes(out);
    return out;
}

streams::IBuffer bufferOf(const Bytes& bytes) {
    const streams::DataWriter writer;
    writer.WriteBytes(bytes);
    return writer.DetachBuffer();
}

/// Wait for `operation`, or for `stop` if there is one, which cancels it.
template <typename Operation>
auto finish(const Operation& operation, HANDLE stop = nullptr) {
    const auto done = std::make_shared<Handle>(makeEvent());
    operation.Completed([done](auto&&, auto&&) { SetEvent(done->get()); });
    const HANDLE waits[2] = {done->get(), stop};
    if (WaitForMultipleObjects(stop ? 2 : 1, waits, FALSE, 60000) != WAIT_OBJECT_0) {
        operation.Cancel();
        throw winrt::hresult_canceled();
    }
    return operation.GetResults();
}

Failure failureOf(const winrt::hresult_error& e) {
    if (e.code() == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return {"AbortError", "the operation was aborted"};
    return networkError("Bluetooth failed: " + winrt::to_string(e.message()));
}

Failure failureOf(gatt::GattCommunicationStatus status) {
    switch (status) {
        case gatt::GattCommunicationStatus::Success: return {};
        case gatt::GattCommunicationStatus::AccessDenied: return {"NotAllowedError", "the system does not allow it"};
        case gatt::GattCommunicationStatus::ProtocolError:
            return {"NotSupportedError", "the device refused the operation"};
        default: return networkError("the device cannot be reached");
    }
}

class WinBluetooth final : public Link {
public:
    WinBluetooth(bt::BluetoothLEDevice device, gatt::GattSession session, SinkPtr sink)
        : device_(std::move(device)), session_(std::move(session)), sink_(std::move(sink)), cancel_(makeEvent()) {
        status_ = device_.ConnectionStatusChanged([sink = sink_](const bt::BluetoothLEDevice& d, const auto&) {
            if (d.ConnectionStatus() == bt::BluetoothConnectionStatus::Disconnected)
                sink->lost(networkError("the device has disconnected"));
        });
    }
    ~WinBluetooth() override {
        try {
            device_.ConnectionStatusChanged(status_);
            for (auto& [handle, token] : listening_) characteristics_.at(handle).ValueChanged(token);
            for (const gatt::GattDeviceService& s : services_) s.Close();
            if (session_) session_.Close();
            device_.Close();
        } catch (...) {
            // The device has gone, and what was held of it with it.
        }
    }

    void cancel() override { SetEvent(cancel_.get()); }
    void resume() override { ResetEvent(cancel_.get()); }

    Reply run(const Request& r) override {
        Reply reply;
        try {
            switch (r.op) {
                case Op::Discover: discover(reply); break;
                case Op::ReadValue: read(r.a, reply); break;
                case Op::WriteValue: write(r, reply); break;
                case Op::Subscribe: listen(r.a, true, reply); break;
                case Op::Unsubscribe: listen(r.a, false, reply); break;
                default: return unsupported();
            }
        } catch (const winrt::hresult_error& e) {
            reply.failure = failureOf(e);
        } catch (const std::out_of_range&) {
            reply.failure = networkError("there is no such attribute");
        }
        return reply;
    }

private:
    void discover(Reply& reply) {
        if (!found_.empty()) {
            reply.text = found_;
            return;
        }
        const auto all = finish(device_.GetGattServicesAsync(bt::BluetoothCacheMode::Uncached), cancel_.get());
        reply.failure = failureOf(all.Status());
        if (reply.failure) return;
        std::vector<GattService> out;
        for (const gatt::GattDeviceService& s : all.Services()) {
            services_.push_back(s);
            GattService service;
            service.uuid = uuidText(s.Uuid());
            const auto inside = finish(s.GetCharacteristicsAsync(bt::BluetoothCacheMode::Uncached), cancel_.get());
            // The system keeps some to itself (its own HID service's): those are shown empty.
            if (inside.Status() == gatt::GattCommunicationStatus::Success) {
                for (const gatt::GattCharacteristic& c : inside.Characteristics()) {
                    GattCharacteristic item;
                    item.handle = ++last_;
                    item.uuid = uuidText(c.Uuid());
                    item.properties = static_cast<uint32_t>(c.CharacteristicProperties());
                    characteristics_.emplace(item.handle, c);
                    const auto below = finish(c.GetDescriptorsAsync(bt::BluetoothCacheMode::Uncached), cancel_.get());
                    if (below.Status() == gatt::GattCommunicationStatus::Success) {
                        for (const gatt::GattDescriptor& d : below.Descriptors()) {
                            item.descriptors.push_back({++last_, uuidText(d.Uuid()), {}});
                            descriptors_.emplace(last_, d);
                        }
                    }
                    service.characteristics.push_back(std::move(item));
                }
            }
            out.push_back(std::move(service));
        }
        reply.text = found_ = gattJson(out);
    }

    void read(uint32_t handle, Reply& reply) {
        const auto d = descriptors_.find(handle);
        const auto value =
            finish(d != descriptors_.end() ? d->second.ReadValueAsync(bt::BluetoothCacheMode::Uncached)
                                           : characteristics_.at(handle).ReadValueAsync(bt::BluetoothCacheMode::Uncached),
                   cancel_.get());
        reply.failure = failureOf(value.Status());
        if (!reply.failure) reply.bytes = bytesOf(value.Value());
    }

    void write(const Request& r, Reply& reply) {
        const auto d = descriptors_.find(r.a);
        if (d != descriptors_.end()) {
            reply.failure = failureOf(finish(d->second.WriteValueAsync(bufferOf(r.bytes)), cancel_.get()));
            return;
        }
        const gatt::GattCharacteristic& c = characteristics_.at(r.a);
        const bool acknowledged =
            r.b == kWriteWithResponse ||
            (r.b == kWriteEither && (c.CharacteristicProperties() & gatt::GattCharacteristicProperties::Write) !=
                                        gatt::GattCharacteristicProperties::None);
        reply.failure = failureOf(finish(c.WriteValueAsync(bufferOf(r.bytes), acknowledged
                                                                                  ? gatt::GattWriteOption::WriteWithResponse
                                                                                  : gatt::GattWriteOption::WriteWithoutResponse),
                                         cancel_.get()));
    }

    void listen(uint32_t handle, bool on, Reply& reply) {
        using Configuration = gatt::GattClientCharacteristicConfigurationDescriptorValue;
        const gatt::GattCharacteristic& c = characteristics_.at(handle);
        const auto known = listening_.find(handle);
        if (on && known == listening_.end()) {
            listening_[handle] = c.ValueChanged([sink = sink_, handle](const auto&, const gatt::GattValueChangedEventArgs& a) {
                sink->data(Packet{handle, bytesOf(a.CharacteristicValue())});
            });
        } else if (!on && known != listening_.end()) {
            c.ValueChanged(known->second);
            listening_.erase(known);
        }
        const bool notifies = (c.CharacteristicProperties() & gatt::GattCharacteristicProperties::Notify) !=
                              gatt::GattCharacteristicProperties::None;
        const Configuration value = !on ? Configuration::None : notifies ? Configuration::Notify : Configuration::Indicate;
        reply.failure =
            failureOf(finish(c.WriteClientCharacteristicConfigurationDescriptorAsync(value), cancel_.get()));
    }

    const bt::BluetoothLEDevice device_;
    const gatt::GattSession session_;
    const SinkPtr sink_;
    const Handle cancel_;
    winrt::event_token status_{};
    std::vector<gatt::GattDeviceService> services_;
    std::map<uint32_t, gatt::GattCharacteristic> characteristics_;
    std::map<uint32_t, gatt::GattDescriptor> descriptors_;
    std::map<uint32_t, winrt::event_token> listening_;
    uint32_t last_ = 0;
    std::string found_;
};

class WinScan final : public Scan {
public:
    explicit WinScan(std::function<void(DeviceInfo)> found) : found_(std::move(found)) {
        watcher_.ScanningMode(adv::BluetoothLEScanningMode::Active);
        token_ = watcher_.Received([this](const auto&, const adv::BluetoothLEAdvertisementReceivedEventArgs& a) {
            try {
                heard(a);
            } catch (const winrt::hresult_error&) {
                // An advertisement that cannot be read is as one not heard.
            }
        });
        watcher_.Start();
    }
    ~WinScan() override {
        try {
            watcher_.Received(token_);
            watcher_.Stop();
        } catch (const winrt::hresult_error&) {
            // The radio went, and the scan with it.
        }
        const std::lock_guard lock(mu_);  // for one being heard
    }

private:
    void heard(const adv::BluetoothLEAdvertisementReceivedEventArgs& a) {
        const std::lock_guard lock(mu_);
        const bool random = a.BluetoothAddressType() == bt::BluetoothAddressType::Random;
        const std::string id = "bt-" + hex(a.BluetoothAddress(), 12) + (random ? "-r" : "-p");
        // A device tells its name and its services in more than one packet.
        DeviceInfo& d = devices_[id];
        bool news = d.id.empty();
        d.kind = Kind::Bluetooth;
        d.id = id;
        d.rssi = a.RawSignalStrengthInDBm();
        const adv::BluetoothLEAdvertisement said = a.Advertisement();
        const std::string name = winrt::to_string(said.LocalName());
        if (!name.empty() && name != d.name) {
            d.name = name;
            news = true;
        }
        for (const winrt::guid& g : said.ServiceUuids()) {
            std::string uuid = uuidText(g);
            if (std::find(d.services.begin(), d.services.end(), uuid) != d.services.end()) continue;
            d.services.push_back(std::move(uuid));
            news = true;
        }
        for (const adv::BluetoothLEManufacturerData& m : said.ManufacturerData()) {
            Bytes data = bytesOf(m.Data());
            Bytes& kept = d.manufacturerData[m.CompanyId()];
            news = news || kept != data;
            kept = std::move(data);
        }
        for (const adv::BluetoothLEAdvertisementDataSection& s : said.DataSections()) {
            if (s.DataType() != 0x16) continue;  // service data by a 16-bit id
            const Bytes data = bytesOf(s.Data());
            if (data.size() < 2) continue;
            Bytes& kept = d.serviceData["0000" + hex(data[0] | data[1] << 8, 4) + "-0000-1000-8000-00805f9b34fb"];
            const Bytes value(data.begin() + 2, data.end());
            news = news || kept != value;
            kept = value;
        }
        if (news) found_(d);
    }

    const std::function<void(DeviceInfo)> found_;
    const adv::BluetoothLEAdvertisementWatcher watcher_;
    winrt::event_token token_{};
    std::mutex mu_;
    std::map<std::string, DeviceInfo> devices_;
};

}  // namespace

bool bluetoothPresent() {
    useWinRt();
    try {
        const bt::BluetoothAdapter adapter = finish(bt::BluetoothAdapter::GetDefaultAsync());
        return adapter && adapter.IsLowEnergySupported() && adapter.IsCentralRoleSupported();
    } catch (const winrt::hresult_error&) {
        return false;
    }
}

std::unique_ptr<Scan> scanBluetooth(std::function<void(DeviceInfo)> found, Failure& why) {
    if (!bluetoothPresent()) {
        why = {"NotFoundError", "there is no Bluetooth adapter"};
        return nullptr;
    }
    try {
        return std::make_unique<WinScan>(std::move(found));
    } catch (const winrt::hresult_error& e) {
        why = failureOf(e);
        return nullptr;
    }
}

std::unique_ptr<Link> openBluetooth(const std::string& id, const SinkPtr& sink, Failure& why) {
    useWinRt();
    if (id.size() != 17 || id.compare(0, 3, "bt-") != 0) {
        why = networkError("the device is not there");
        return nullptr;
    }
    try {
        const uint64_t address = std::stoull(id.substr(3, 12), nullptr, 16);
        const auto type = id.back() == 'r' ? bt::BluetoothAddressType::Random : bt::BluetoothAddressType::Public;
        const bt::BluetoothLEDevice device = finish(bt::BluetoothLEDevice::FromBluetoothAddressAsync(address, type));
        if (!device) {
            why = networkError("the device is not there");
            return nullptr;
        }
        const gatt::GattSession session = finish(gatt::GattSession::FromDeviceIdAsync(device.BluetoothDeviceId()));
        if (session) session.MaintainConnection(true);
        // Asking for its services is what connects.
        const auto services = finish(device.GetGattServicesAsync(bt::BluetoothCacheMode::Uncached));
        why = failureOf(services.Status());
        if (why) return nullptr;
        return std::make_unique<WinBluetooth>(device, session, sink);
    } catch (const winrt::hresult_error& e) {
        why = failureOf(e);
    } catch (const std::exception&) {
        why = networkError("the device is not there");
    }
    return nullptr;
}

}  // namespace bro::platform::devices
