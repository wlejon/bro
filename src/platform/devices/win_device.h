#pragma once

// What the Windows backends share: handles, overlapped I/O that can be cut
// short, and the device interfaces SetupAPI lists.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "platform/devices/backend.h"

#include <string>
#include <utility>
#include <vector>

namespace bro::platform::devices {

class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE h) : h_(h == INVALID_HANDLE_VALUE ? nullptr : h) {}
    Handle(Handle&& o) noexcept : h_(std::exchange(o.h_, nullptr)) {}
    Handle& operator=(Handle&& o) noexcept {
        std::swap(h_, o.h_);
        return *this;
    }
    ~Handle() {
        if (h_) CloseHandle(h_);
    }
    HANDLE get() const { return h_; }
    explicit operator bool() const { return h_ != nullptr; }

private:
    HANDLE h_ = nullptr;
};

/// A manual-reset event, not set.
inline Handle makeEvent() { return Handle(CreateEventW(nullptr, TRUE, FALSE, nullptr)); }

/// Do what `start` begins and wait for it, or for `stop`, which cancels it.
/// ERROR_SUCCESS, or why not.
template <typename Start>
DWORD overlapped(HANDLE file, HANDLE stop, DWORD& moved, Start start) {
    moved = 0;
    const Handle done = makeEvent();
    OVERLAPPED o{};
    o.hEvent = done.get();
    if (!start(&o)) {
        const DWORD error = GetLastError();
        if (error != ERROR_IO_PENDING) return error;
    }
    const HANDLE waits[2] = {o.hEvent, stop};
    if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) CancelIoEx(file, &o);
    return GetOverlappedResult(file, &o, &moved, TRUE) ? ERROR_SUCCESS : GetLastError();
}

inline bool isSet(HANDLE event) { return WaitForSingleObject(event, 0) == WAIT_OBJECT_0; }

/// `what` and the system's words for `error`.
std::string windowsError(const std::string& what, DWORD error);
/// Why a device did not open.
Failure openFailure(DWORD error);
/// Why a request failed; AbortError when it was cut short.
Reply ioFailure(const std::string& what, DWORD error, bool cancelled);

struct DeviceInterface {
    std::string path, instance, container, name, manufacturer, hardwareId;
};
enum class InterfaceClass { ComPort, Hid };
std::vector<DeviceInterface> deviceInterfaces(InterfaceClass which);

}  // namespace bro::platform::devices
