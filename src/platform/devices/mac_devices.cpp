// macOS: serial ports and HID devices by IOKit.

#include "platform/devices/mac_device.h"

#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/serial/IOSerialKeys.h>
#include <IOKit/serial/ioss.h>
#include <sys/ioctl.h>
#include <termios.h>

#include <algorithm>
#include <map>

namespace bro::platform::devices {

namespace {

// A property of `service` or of what it hangs from.
CfRef<CFTypeRef> above(io_service_t service, CFStringRef key) {
    return CfRef<CFTypeRef>(IORegistryEntrySearchCFProperty(service, kIOServicePlane, key, kCFAllocatorDefault,
                                                            kIORegistryIterateRecursively | kIORegistryIterateParents));
}

std::string text(IOHIDDeviceRef device, CFStringRef key) { return cfText(IOHIDDeviceGetProperty(device, key)); }
int number(IOHIDDeviceRef device, CFStringRef key) { return cfNumber(IOHIDDeviceGetProperty(device, key)); }

class MacHid final : public Link {
public:
    MacHid(CfRef<IOHIDDeviceRef> device, bool numbered, SinkPtr sink)
        : device_(std::move(device)), numbered_(numbered), sink_(std::move(sink)),
          input_(static_cast<size_t>(std::max(1, number(device_.get(), CFSTR(kIOHIDMaxInputReportSizeKey))))),
          loop_(
              [this](CFRunLoopRef loop) {
                  IOHIDDeviceRegisterInputReportCallback(device_.get(), input_.data(),
                                                         static_cast<CFIndex>(input_.size()), &MacHid::received, this);
                  IOHIDDeviceRegisterRemovalCallback(device_.get(), &MacHid::removed, this);
                  IOHIDDeviceScheduleWithRunLoop(device_.get(), loop, kCFRunLoopDefaultMode);
              },
              [this](CFRunLoopRef loop) {
                  IOHIDDeviceRegisterInputReportCallback(device_.get(), input_.data(),
                                                         static_cast<CFIndex>(input_.size()), nullptr, nullptr);
                  IOHIDDeviceRegisterRemovalCallback(device_.get(), nullptr, nullptr);
                  IOHIDDeviceUnscheduleFromRunLoop(device_.get(), loop, kCFRunLoopDefaultMode);
                  if (!gone_) IOHIDDeviceClose(device_.get(), kIOHIDOptionsTypeNone);
              }) {}

    Reply run(const Request& r) override {
        if (gone_) return failed("NetworkError", "the device has been lost");
        if (r.op == Op::Output) return send(kIOHIDReportTypeOutput, r);
        if (r.op == Op::Feature) return send(kIOHIDReportTypeFeature, r);
        if (r.op != Op::GetFeature) return unsupported();
        Reply reply;
        CFIndex size = std::max(1, number(device_.get(), CFSTR(kIOHIDMaxFeatureReportSizeKey))) + 1;
        reply.bytes.resize(static_cast<size_t>(size));
        reply.bytes[0] = static_cast<uint8_t>(r.a);
        const IOReturn result = IOHIDDeviceGetReport(device_.get(), kIOHIDReportTypeFeature, r.a, reply.bytes.data(), &size);
        if (result != kIOReturnSuccess) return error("the report could not be read", result);
        reply.bytes.resize(static_cast<size_t>(size));
        return reply;
    }

private:
    static Reply error(const char* what, IOReturn result) {
        return failed("NetworkError", std::string(what) + ": IOKit error " + hex(static_cast<uint32_t>(result), 8));
    }
    Reply send(IOHIDReportType type, const Request& r) {
        Bytes report;
        if (r.a) report.push_back(static_cast<uint8_t>(r.a));
        report.insert(report.end(), r.bytes.begin(), r.bytes.end());
        const IOReturn result =
            IOHIDDeviceSetReport(device_.get(), type, r.a, report.data(), static_cast<CFIndex>(report.size()));
        return result == kIOReturnSuccess ? Reply{} : error("the report could not be sent", result);
    }
    static void received(void* self, IOReturn result, void*, IOHIDReportType, uint32_t id, uint8_t* report,
                         CFIndex size) {
        auto* me = static_cast<MacHid*>(self);
        if (result != kIOReturnSuccess || size < 1) return;
        me->sink_->data(Packet{me->numbered_ ? id : 0u, Bytes(report + (me->numbered_ ? 1 : 0), report + size)});
    }
    static void removed(void* self, IOReturn, void*) {
        auto* me = static_cast<MacHid*>(self);
        me->gone_ = true;
        me->sink_->lost(networkError("the device has been lost"));
    }

    const CfRef<IOHIDDeviceRef> device_;
    const bool numbered_;
    const SinkPtr sink_;
    Bytes input_;
    std::atomic<bool> gone_{false};
    RunLoopThread loop_;
};

class MacWatch final : public Watch {
public:
    explicit MacWatch(std::function<void()> changed)
        : changed_(std::move(changed)), midi_(watchMidi(changed_)), port_(IONotificationPortCreate(MACH_PORT_NULL)),
          loop_(
              [this](CFRunLoopRef loop) {
                  CFRunLoopAddSource(loop, IONotificationPortGetRunLoopSource(port_), kCFRunLoopDefaultMode);
                  for (const char* service : {kIOSerialBSDServiceValue, kIOHIDDeviceKey}) {
                      for (const char* when : {kIOMatchedNotification, kIOTerminatedNotification}) {
                          io_iterator_t it = 0;
                          if (IOServiceAddMatchingNotification(port_, when, IOServiceMatching(service),
                                                               &MacWatch::called, this, &it) != KERN_SUCCESS)
                              continue;
                          drain(it);  // which arms it
                          iterators_.push_back(it);
                      }
                  }
              },
              [this](CFRunLoopRef) {
                  for (const io_iterator_t it : iterators_) IOObjectRelease(it);
                  IONotificationPortDestroy(port_);
              }) {}

private:
    static void drain(io_iterator_t it) {
        while (const io_object_t o = IOIteratorNext(it)) IOObjectRelease(o);
    }
    static void called(void* self, io_iterator_t it) {
        drain(it);
        static_cast<MacWatch*>(self)->changed_();
    }

    const std::function<void()> changed_;
    const std::unique_ptr<Watch> midi_;
    const IONotificationPortRef port_;
    std::vector<io_iterator_t> iterators_;
    RunLoopThread loop_;
};

}  // namespace

bool setOddSpeed(int fd, uint32_t baud) {
    speed_t speed = baud;
    return ::ioctl(fd, IOSSIOSPEED, &speed) == 0;
}

std::vector<DeviceInfo> listSerial() {
    std::vector<DeviceInfo> out;
    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(MACH_PORT_NULL, IOServiceMatching(kIOSerialBSDServiceValue), &it) != KERN_SUCCESS)
        return out;
    while (const io_service_t service = IOIteratorNext(it)) {
        DeviceInfo d;
        d.kind = Kind::Serial;
        const CfRef<CFTypeRef> path(
            IORegistryEntryCreateCFProperty(service, CFSTR(kIOCalloutDeviceKey), kCFAllocatorDefault, 0));
        d.path = cfText(path.get());
        d.vendorId = cfNumber(above(service, CFSTR("idVendor")).get());
        d.productId = cfNumber(above(service, CFSTR("idProduct")).get());
        d.manufacturer = cfText(above(service, CFSTR("USB Vendor Name")).get());
        if (d.vendorId >= 0) d.name = cfText(above(service, CFSTR("USB Product Name")).get());
        const std::string file = d.path.substr(d.path.rfind('/') + 1);
        if (d.name.empty()) d.name = file;
        // The system names a port by its device's serial number, or its socket.
        d.id = "serial:" + file;
        const int location = cfNumber(above(service, CFSTR("locationID")).get(), 0);
        if (location) d.group = "usb:" + hex(static_cast<uint32_t>(location), 8);
        if (!d.path.empty()) out.push_back(std::move(d));
        IOObjectRelease(service);
    }
    IOObjectRelease(it);
    return out;
}

std::vector<DeviceInfo> listHid() {
    std::vector<DeviceInfo> out;
    const CfRef<IOHIDManagerRef> manager(IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone));
    if (!manager) return out;
    IOHIDManagerSetDeviceMatching(manager.get(), nullptr);
    const CfRef<CFSetRef> set(IOHIDManagerCopyDevices(manager.get()));
    if (!set) return out;
    std::vector<const void*> all(static_cast<size_t>(CFSetGetCount(set.get())));
    CFSetGetValues(set.get(), all.data());
    std::map<uint64_t, IOHIDDeviceRef> ordered;
    for (const void* p : all) {
        auto* device = static_cast<IOHIDDeviceRef>(const_cast<void*>(p));
        uint64_t entry = 0;
        if (IORegistryEntryGetRegistryEntryID(IOHIDDeviceGetService(device), &entry) == KERN_SUCCESS)
            ordered[entry] = device;
    }
    std::map<std::string, int> seen;
    for (const auto& [entry, device] : ordered) {
        DeviceInfo d;
        d.kind = Kind::Hid;
        d.path = std::to_string(entry);
        d.vendorId = number(device, CFSTR(kIOHIDVendorIDKey));
        d.productId = number(device, CFSTR(kIOHIDProductIDKey));
        d.name = text(device, CFSTR(kIOHIDProductKey));
        d.manufacturer = text(device, CFSTR(kIOHIDManufacturerKey));
        const std::string serial = text(device, CFSTR(kIOHIDSerialNumberKey));
        const int location = cfNumber(IOHIDDeviceGetProperty(device, CFSTR(kIOHIDLocationIDKey)), 0);
        d.group = "hid:" + hex(static_cast<uint32_t>(d.vendorId), 4) + ":" + hex(static_cast<uint32_t>(d.productId), 4) +
                  ":" + (serial.empty() ? hex(static_cast<uint32_t>(location), 8) : serial);
        d.id = d.group + ":" + std::to_string(number(device, CFSTR(kIOHIDPrimaryUsagePageKey))) + "-" +
               std::to_string(number(device, CFSTR(kIOHIDPrimaryUsageKey)));
        if (const int n = seen[d.id]++) d.id += "#" + std::to_string(n + 1);
        const CFTypeRef descriptor = IOHIDDeviceGetProperty(device, CFSTR(kIOHIDReportDescriptorKey));
        if (descriptor && CFGetTypeID(descriptor) == CFDataGetTypeID()) {
            const auto data = static_cast<CFDataRef>(descriptor);
            d.collections = parseHidDescriptor(CFDataGetBytePtr(data), static_cast<size_t>(CFDataGetLength(data)));
        }
        out.push_back(std::move(d));
    }
    return out;
}

std::unique_ptr<Link> openHid(const DeviceInfo& device, const SinkPtr& sink, Failure& why) {
    const io_service_t service =
        IOServiceGetMatchingService(MACH_PORT_NULL, IORegistryEntryIDMatching(std::stoull(device.path)));
    CfRef<IOHIDDeviceRef> opened(service ? IOHIDDeviceCreate(kCFAllocatorDefault, service) : nullptr);
    if (service) IOObjectRelease(service);
    if (!opened) {
        why = networkError("the device is not there");
        return nullptr;
    }
    const IOReturn result = IOHIDDeviceOpen(opened.get(), kIOHIDOptionsTypeNone);
    if (result != kIOReturnSuccess) {
        why = networkError(result == kIOReturnExclusiveAccess ? "the device is in use"
                           : result == kIOReturnNotPermitted  ? "the system does not let this user open the device"
                                                              : "the device could not be opened");
        return nullptr;
    }
    return std::make_unique<MacHid>(std::move(opened), hidReports(device.collections).numbered, sink);
}

std::unique_ptr<Watch> watchDevices(std::function<void()> changed) {
    return std::make_unique<MacWatch>(std::move(changed));
}

}  // namespace bro::platform::devices
