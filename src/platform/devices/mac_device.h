#pragma once

// What the macOS backends share: Core Foundation references, and a thread that
// runs a run loop.

#include "platform/devices/backend.h"

#include <CoreFoundation/CoreFoundation.h>

#include <atomic>
#include <functional>
#include <future>
#include <string>
#include <thread>
#include <utility>

namespace bro::platform::devices {

/// Owns what a Create or Copy function returned.
template <typename T>
class CfRef {
public:
    CfRef() = default;
    explicit CfRef(T ref) : ref_(ref) {}
    CfRef(CfRef&& o) noexcept : ref_(std::exchange(o.ref_, nullptr)) {}
    CfRef& operator=(CfRef&& o) noexcept {
        std::swap(ref_, o.ref_);
        return *this;
    }
    ~CfRef() {
        if (ref_) CFRelease(ref_);
    }
    T get() const { return ref_; }
    explicit operator bool() const { return ref_ != nullptr; }

private:
    T ref_ = nullptr;
};

inline std::string cfText(CFTypeRef value) {
    if (!value || CFGetTypeID(value) != CFStringGetTypeID()) return {};
    char buf[512];
    return CFStringGetCString(static_cast<CFStringRef>(value), buf, sizeof(buf), kCFStringEncodingUTF8) ? buf : "";
}

inline int cfNumber(CFTypeRef value, int otherwise = -1) {
    int n = otherwise;
    if (value && CFGetTypeID(value) == CFNumberGetTypeID())
        CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberIntType, &n);
    return n;
}

/// `begin` and then `end` on a thread whose run loop runs in between.
class RunLoopThread {
public:
    RunLoopThread(std::function<void(CFRunLoopRef)> begin, std::function<void(CFRunLoopRef)> end) {
        std::promise<CFRunLoopRef> started;
        std::future<CFRunLoopRef> loop = started.get_future();
        thread_ = std::thread([this, begin = std::move(begin), end = std::move(end), &started] {
            const CFRunLoopRef mine = CFRunLoopGetCurrent();
            begin(mine);
            started.set_value(mine);
            while (!stopping_)
                if (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.25, false) == kCFRunLoopRunFinished)
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
            end(mine);
        });
        loop_ = loop.get();
    }
    ~RunLoopThread() {
        stopping_ = true;
        CFRunLoopStop(loop_);
        thread_.join();
    }

private:
    std::atomic<bool> stopping_{false};
    CFRunLoopRef loop_ = nullptr;
    std::thread thread_;
};

/// Calls `changed` when a MIDI port came or went (mac_midi.cpp).
std::unique_ptr<Watch> watchMidi(std::function<void()> changed);

}  // namespace bro::platform::devices
