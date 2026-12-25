#pragma once
// The Win32 backend's Window. Internal to src/platform/win32.
//
// Desktop coordinates are physical pixels and the process is per-monitor DPI
// aware. The engine sees CSS px inside a window: m_cssScale physical pixels
// each, the scale of the display the window is on (1.5 at 150%), so a page
// is the size it would be in a browser and renders at full resolution. A
// window that moves to a display of another scale keeps its CSS size.

#include "platform/win32/win32_backend.h"
#include "platform/win32/win32_click_through.h"

#include <cmath>
#include <map>

namespace bro::platform {

class Win32Window final : public Window, private TextInput, private Cursor {
public:
    explicit Win32Window(const WindowConfig& config);
    ~Win32Window() override;

    HWND hwnd() const { return m_hwnd; }
    float cssScale() const { return m_cssScale; }
    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp);
    /// A drag took the pointer: OLE swallows the release that ends it.
    void forgetButtons();
    /// Windows (or OLE) runs a message loop of its own until the matching call:
    /// a timer keeps the engine's frames going from inside it.
    void modalLoop(bool entered);

    uint32_t windowId() const override { return m_id; }
    GraphicsBackend backend() const override { return m_backend; }
    bool createVulkanSurface(VkInstance instance, VkSurfaceKHR* surface) override;
    bool displayAdapterLuid(uint8_t luid[8]) const override;
    void setVSync(bool enabled) override { m_vsyncPref = enabled; }
    bool vsyncPreference() const override { return m_vsyncPref; }
    bool startDrag(const DragSource& drag) override;

    uint32_t getWidth() const override { return m_width; }
    uint32_t getHeight() const override { return m_height; }
    void setSize(uint32_t width, uint32_t height) override { m_width = width; m_height = height; }
    void getSize(int& w, int& h) const override;
    void getSizeInPixels(int& w, int& h) const override;
    float getPixelDensity() const override { return m_cssScale; }
    float getDisplayScale() const override { return m_displayScale; }
    void setWindowSize(uint32_t width, uint32_t height) override;
    void setPosition(int x, int y) override;
    void getPosition(int& x, int& y) const override;
    void setMinimumSize(int w, int h) override;
    void getMinimumSize(int& w, int& h) const override { w = m_minW; h = m_minH; }
    void setMaximumSize(int w, int h) override;
    void getMaximumSize(int& w, int& h) const override { w = m_maxW; h = m_maxH; }

    void setTitle(const std::string& title) override;
    std::string getTitle() const override { return m_title; }
    float getOpacity() const override { return m_opacity; }
    void setOpacity(float opacity) override;
    void setResizable(bool resizable) override;
    void setBorderless(bool borderless) override;
    bool isBorderless() const override { return m_borderless; }
    void setAlwaysOnTop(bool onTop) override;
    bool isAlwaysOnTop() const override { return m_alwaysOnTop; }
    void setFullscreen(bool fullscreen) override;
    bool isFullscreen() const override { return m_fullscreen; }
    bool setKeepAwake(bool on) override;
    void minimize() override;
    void maximize() override;
    void restore() override;
    bool isMinimized() const override { return IsIconic(m_hwnd) != 0; }
    bool isMaximized() const override { return IsZoomed(m_hwnd) != 0; }
    bool isHidden() const override;
    void show() override;
    void hide() override;
    void sync() override {}
    void raise() override;
    bool isFocused() const override { return m_focused; }
    bool flash(bool on = true) override;
    void setIcon(const std::string& pngPath) override;
    bool setIconPixels(int width, int height, const uint8_t* rgba) override;

    uint32_t currentDisplay() const override;
    bool moveToDisplay(uint32_t displayId) override;

    bool isTransparent() const override { return m_transparent; }
    bool setClickThrough(bool on) override;
    bool isClickThrough() const override { return m_clickThroughOn; }
    void setInputTest(std::function<bool(float x, float y)> takesInput) override;
    void refreshInputTest() override;
    /// Act on what the pointer hook saw since the last pump.
    void applyClickThrough() { if (m_clickThrough) m_clickThrough->apply(); }

    TextInput& textInput() override { return *this; }
    bool takesText() const { return m_textOn; }
    Cursor& cursor() override { return *this; }
    void setKeyboardGrab(bool on) override;
    NativeHandle nativeHandle() const override;

private:
    // TextInput (win32_ime.cpp)
    void start() override;
    void stop() override;
    void setArea(int x, int y, int w, int h, int cursor) override;
    void placeIme();
    bool imeMessage(UINT msg, WPARAM wp, LPARAM& lp, LRESULT& result);
    void charMessage(wchar_t unit);
    // Cursor
    void setShape(CursorShape shape) override;
    void setRelativeMode(bool enabled) override;
    void warp(float x, float y) override;
    void applyCursor();
    void applyRelative();

    // Geometry
    int toPx(float css) const { return static_cast<int>(std::lround(css * m_cssScale)); }
    int toCss(int px) const { return static_cast<int>(std::lround(px / m_cssScale)); }
    float css(int px) const { return static_cast<float>(px) / m_cssScale; }
    DWORD style() const;
    RECT frame() const;  // the frame around a client area: left and top negative
    RECT frameAt(UINT dpi) const;
    void place(const WindowConfig& config, bool scaled);
    void setClientSizePx(int w, int h);
    void restyle();
    void refreshScale();
    void sized(WPARAM how);
    void applyOpacity();
    void applyTheme();

    // Messages (win32_messages.cpp)
    void mouseMoved(LPARAM lp, WPARAM keys);
    void mouseButton(int button, bool down, LPARAM lp);
    void releaseMissedButtons(WPARAM keys);
    void rawMotion(HRAWINPUT input);
    bool pointerMessage(UINT msg, WPARAM wp);
    void penReports(UINT32 pointerId);
    void penBarrel(bool down, POINT p);
    void mouseReports(POINT p);
    void wheel(float dx, float dy, LPARAM lp);
    void focusChanged(bool focused);

    HWND m_hwnd = nullptr;
    uint32_t m_id = 0;
    std::string m_title;
    uint32_t m_width = 0, m_height = 0;
    int m_minW = 0, m_minH = 0, m_maxW = 0, m_maxH = 0;  // CSS px
    int m_clientW = 0, m_clientH = 0;                    // px, kept through a minimize
    float m_opacity = 1.0f;
    float m_displayScale = 1.0f, m_cssScale = 1.0f;
    GraphicsBackend m_backend;
    bool m_scaled = true;      // m_cssScale follows the display
    bool m_keepHidden = false;
    bool m_vsyncPref = true, m_alwaysOnTop = false, m_borderless = false, m_resizable = true;
    bool m_transparent = false, m_fullscreen = false, m_focused = false;
    bool m_creating = true, m_erased = false;
    enum class Show : uint8_t { Normal, Minimized, Maximized } m_shown = Show::Normal;
    WINDOWPLACEMENT m_beforeFullscreen{};
    int m_modalDepth = 0;
    bool m_exactSize = false;  // our own SetWindowPos: the size is not Windows' to limit
    int m_showCommand = SW_SHOW;  // how a hidden window comes up (minimize / maximize meanwhile)
    HICON m_iconBig = nullptr, m_iconSmall = nullptr;
    HANDLE m_awake = nullptr;  // the power request, while setKeepAwake is on

    // Pointer
    bool m_pointerIn = false, m_relative = false, m_relativeApplied = false;
    unsigned m_buttons = 0;       // bit n: button n is down
    POINT m_pointer{-1, -1};      // client px
    POINT m_lastAbsolute{-1, -1}; // a raw device that reports absolute positions
    CursorShape m_cursorShape = CursorShape::Default;
    std::map<uint32_t, uint64_t> m_touches;  // pointer id -> finger id
    bool m_pen = false;           // the engine was last told of a pen
    bool m_penBarrel = false;     // its barrel button, pressed while its tip is down, is the right button
    DWORD m_reported = 0;        // the message time mouse reports are told up to

    // Text
    bool m_textOn = false, m_composing = false;
    wchar_t m_highSurrogate = 0;
    RECT m_textArea{};
    int m_textCursor = 0;

    bool m_clickThroughOn = false;
    std::function<bool(float, float)> m_inputTest;
    std::unique_ptr<Win32ClickThrough> m_clickThrough;
};

}  // namespace bro::platform
