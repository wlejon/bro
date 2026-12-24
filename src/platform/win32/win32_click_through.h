#pragma once
// Click-through (Window::setClickThrough) on Windows; see the .cpp.

#include <functional>
#include <memory>

struct HWND__;

namespace bro::platform {

class Win32Window;

class Win32ClickThrough {
public:
    static std::unique_ptr<Win32ClickThrough> create(Win32Window& window);
    virtual ~Win32ClickThrough() = default;
    virtual void setEnabled(bool on) = 0;
    virtual void setTest(std::function<bool(float x, float y)> takesInput) = 0;
    /// Ask the test again where the pointer is.
    virtual void refresh() = 0;
    /// Act on what the pointer did since the last call. Cheap when nothing.
    virtual void apply() = 0;
    /// The window's opacity rewrote its layered style: put the tracker's back.
    virtual void restyle() = 0;
};

}  // namespace bro::platform
