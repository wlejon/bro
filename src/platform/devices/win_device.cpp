#include "platform/devices/win_device.h"

#include <objbase.h>
#include <initguid.h>

#include <cfgmgr32.h>
#include <devpkey.h>
#include <hidclass.h>
#include <ntddser.h>
#include <setupapi.h>

#include "platform/desktop_platform.h"

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "cfgmgr32.lib")

namespace bro::platform::devices {

namespace {

std::string deviceText(HDEVINFO set, SP_DEVINFO_DATA& device, DWORD property) {
    wchar_t buf[1024] = {};
    // Two short of the end, so that a list or an unended string still ends.
    if (!SetupDiGetDeviceRegistryPropertyW(set, &device, property, nullptr, reinterpret_cast<BYTE*>(buf),
                                           sizeof(buf) - 2 * sizeof(wchar_t), nullptr))
        return {};
    return desktop::wideToUtf8(buf);
}

class WinWatch final : public Watch {
public:
    explicit WinWatch(std::function<void()> changed) : changed_(std::move(changed)) {
        CM_NOTIFY_FILTER filter{};
        filter.cbSize = sizeof(filter);
        filter.Flags = CM_NOTIFY_FILTER_FLAG_ALL_INTERFACE_CLASSES;
        filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
        if (CM_Register_Notification(&filter, this, &WinWatch::called, &notification_) != CR_SUCCESS)
            notification_ = nullptr;
    }
    ~WinWatch() override {
        if (notification_) CM_Unregister_Notification(notification_);  // waits for a call in progress
    }

private:
    static DWORD CALLBACK called(HCMNOTIFICATION, PVOID context, CM_NOTIFY_ACTION, PCM_NOTIFY_EVENT_DATA, DWORD) {
        static_cast<WinWatch*>(context)->changed_();
        return ERROR_SUCCESS;
    }

    const std::function<void()> changed_;
    HCMNOTIFICATION notification_ = nullptr;
};

}  // namespace

std::string windowsError(const std::string& what, DWORD error) {
    wchar_t buf[512] = {};
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0, buf,
                                   512, nullptr);
    std::wstring text(buf, n);
    while (!text.empty() && (text.back() <= L' ' || text.back() == L'.')) text.pop_back();
    return what + ": " + (text.empty() ? "error " + std::to_string(error) : desktop::wideToUtf8(text));
}

Failure openFailure(DWORD error) {
    if (error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION)
        return networkError("the device is in use, or may not be opened");
    return networkError(windowsError("the device could not be opened", error));
}

Reply ioFailure(const std::string& what, DWORD error, bool cancelled) {
    if (cancelled && error == ERROR_OPERATION_ABORTED) return failed("AbortError", "the operation was aborted");
    return failed("NetworkError", windowsError(what, error));
}

std::vector<DeviceInterface> deviceInterfaces(InterfaceClass which) {
    std::vector<DeviceInterface> out;
    const GUID& guid = which == InterfaceClass::Hid ? GUID_DEVINTERFACE_HID : GUID_DEVINTERFACE_COMPORT;
    const HDEVINFO set = SetupDiGetClassDevsW(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return out;
    for (DWORD i = 0;; ++i) {
        SP_DEVICE_INTERFACE_DATA face{};
        face.cbSize = sizeof(face);
        if (!SetupDiEnumDeviceInterfaces(set, nullptr, &guid, i, &face)) break;
        DWORD size = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &face, nullptr, 0, &size, nullptr);
        if (size < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
        std::vector<uint64_t> room(size / sizeof(uint64_t) + 1);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(room.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        SP_DEVINFO_DATA device{};
        device.cbSize = sizeof(device);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &face, detail, size, nullptr, &device)) continue;

        DeviceInterface d;
        d.path = desktop::wideToUtf8(detail->DevicePath);
        wchar_t instance[MAX_DEVICE_ID_LEN + 1] = {};
        if (SetupDiGetDeviceInstanceIdW(set, &device, instance, MAX_DEVICE_ID_LEN, nullptr))
            d.instance = desktop::wideToUtf8(instance);
        GUID container{};
        DEVPROPTYPE type = 0;
        if (SetupDiGetDevicePropertyW(set, &device, &DEVPKEY_Device_ContainerId, &type,
                                      reinterpret_cast<BYTE*>(&container), sizeof(container), nullptr, 0) &&
            type == DEVPROP_TYPE_GUID) {
            wchar_t text[64] = {};
            if (StringFromGUID2(container, text, 64)) d.container = desktop::wideToUtf8(text);
        }
        d.name = deviceText(set, device, SPDRP_FRIENDLYNAME);
        if (d.name.empty()) d.name = deviceText(set, device, SPDRP_DEVICEDESC);
        d.manufacturer = deviceText(set, device, SPDRP_MFG);
        d.hardwareId = deviceText(set, device, SPDRP_HARDWAREID);
        out.push_back(std::move(d));
    }
    SetupDiDestroyDeviceInfoList(set);
    return out;
}

std::unique_ptr<Watch> watchDevices(std::function<void()> changed) {
    return std::make_unique<WinWatch>(std::move(changed));
}

}  // namespace bro::platform::devices
