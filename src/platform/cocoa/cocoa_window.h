#pragma once
// The Cocoa backend's Window. Internal to src/platform/cocoa.
//
// Window coordinates are points, which are CSS px, on every display; the
// drawable has the display's backing scale (2 on a Retina display) pixels to
// each. A window that moves to a display of another scale keeps its size.

#include "platform/cocoa/cocoa_backend.h"

#include <optional>

namespace bro::platform {
class CocoaWindow;
}

/// A window's content: the layer frames are presented to, the pointer, the
/// text being composed, and what is dropped on it.
@interface BroView : NSView <NSTextInputClient>
@property(nonatomic) bro::platform::CocoaWindow* owner;  // null once the window is gone
@property(nonatomic) BOOL metal;                         // frames come from Vulkan: set before wantsLayer
/// Give the input method a key. `leftOver` is called when it is the page's as
/// well, in its place among the text events the key makes.
- (void)takeKey:(NSEvent*)event leftOver:(void (^)(void))leftOver;
/// Text entry stopped: whatever was being composed is gone.
- (void)dropComposition;
@end

namespace bro::platform {

class CocoaWindow final : public Window, private TextInput, private Cursor {
public:
    explicit CocoaWindow(const WindowConfig& config);
    ~CocoaWindow() override;

    NSWindow* nswindow() const { return m_window; }
    BroView* view() const { return m_view; }

    uint32_t windowId() const override { return m_id; }
    GraphicsBackend backend() const override { return m_backend; }
    bool createVulkanSurface(VkInstance instance, VkSurfaceKHR* surface) override;
    void setVSync(bool enabled) override { m_vsyncPref = enabled; }
    bool vsyncPreference() const override { return m_vsyncPref; }
    bool startDrag(const DragSource& drag) override;

    uint32_t getWidth() const override { return m_width; }
    uint32_t getHeight() const override { return m_height; }
    void setSize(uint32_t width, uint32_t height) override { m_width = width; m_height = height; }
    void getSize(int& w, int& h) const override;
    void getSizeInPixels(int& w, int& h) const override;
    float getPixelDensity() const override { return m_scale; }
    float getDisplayScale() const override { return m_scale; }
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
    bool isMinimized() const override { return m_window.miniaturized; }
    bool isMaximized() const override { return m_zoomed; }
    bool isHidden() const override { return m_hidden || (NSApp && NSApp.hidden); }
    void show() override;
    void hide() override;
    void sync() override;
    void raise() override;
    bool isFocused() const override { return m_focused; }
    bool flash(bool on = true) override;
    void setIcon(const std::string& pngPath) override;
    bool setIconPixels(int width, int height, const uint8_t* rgba) override;

    uint32_t currentDisplay() const override;
    bool moveToDisplay(uint32_t displayId) override;

    bool isTransparent() const override { return m_transparent; }
    bool setClickThrough(bool on) override;
    bool isClickThrough() const override { return m_clickThrough; }
    bool wantsInputRegion() const override { return true; }
    void setInputRegion(const std::vector<WindowRect>& rects) override;

    TextInput& textInput() override { return *this; }
    bool takesText() const { return m_textOn; }
    Cursor& cursor() override { return *this; }
    void setKeyboardGrab(bool on) override;
    NativeHandle nativeHandle() const override;

    // --- From the view (cocoa_view.mm) ---

    void mouseMoved(NSEvent* event);
    void mouseButton(int button, bool down, NSEvent* event);
    void penReport(NSEvent* event, NSPoint at);
    void mouseEntered();
    void mouseExited();
    void wheel(NSEvent* event);
    /// A drag took the pointer: AppKit keeps the release that ends it.
    void forgetButtons() { m_buttons = 0; }
    NSCursor* currentCursor() const;
    /// The caret, in the view, for the input method's own window.
    NSRect caretRect() const { return m_caret; }

    // --- From the window's delegate (cocoa_window.mm) ---

    void resized();
    void scaleChanged();
    void focusChanged(bool focused);
    void minimizedChanged(bool minimized);
    void occlusionChanged();
    void fullscreenWill(bool enter);
    void fullscreenDid(bool enter, bool failed = false);
    void zoomChanged();
    void closeAsked();

private:
    // TextInput (cocoa_view.mm)
    void start() override;
    void stop() override;
    void setArea(int x, int y, int w, int h, int cursor) override;
    // Cursor
    void setShape(CursorShape shape) override;
    void setRelativeMode(bool enabled) override;
    void warp(float x, float y) override;
    void applyRelative();
    void warpDesktop(NSPoint viewPoint);

    NSWindowStyleMask style() const;
    void restyle();
    void applyStyle();
    void applyLimits();
    void applyLevel();
    NSRect placement(const WindowConfig& config);
    void setContentRect(NSRect content);  // AppKit's desktop coordinates
    NSRect contentRect() const;
    NSSize limited(NSSize size) const;
    void keepAwake(bool on);
    void followPointer();
    cocoa::Event event(cocoa::Event::Kind kind) const;

    NSWindow* m_window = nil;
    BroView* m_view = nil;
    id<NSWindowDelegate> m_delegate = nil;
    uint32_t m_id = 0;
    std::string m_title;
    uint32_t m_width = 0, m_height = 0;
    int m_minW = 0, m_minH = 0, m_maxW = 0, m_maxH = 0;
    NSSize m_size{};  // the content's, as last reported
    float m_scale = 1.0f, m_opacity = 1.0f;
    GraphicsBackend m_backend;
    bool m_vsyncPref, m_alwaysOnTop, m_borderless, m_resizable, m_transparent = false;
    bool m_creating = true, m_hidden = true, m_focused = false, m_zoomed = false, m_occluded = false;
    std::optional<NSRect> m_beforeZoom;  // where maximize() found it
    enum class Show : uint8_t { Normal, Minimized, Maximized } m_showAs = Show::Normal;  // a hidden window's next show

    // Fullscreen is a space of its own, which macOS animates into: what was
    // asked for, whether it is under way, and what the window is now.
    bool m_fullscreen = false, m_inTransition = false, m_inFullscreen = false;
    NSSize m_sizeAfterFullscreen{};  // set while fullscreen; zero: as before it
    id<NSObject> m_awake = nil, m_askedAwake = nil;  // fullscreen's own, and setKeepAwake's

    // Pointer
    bool m_pointerIn = false, m_relative = false, m_relativeApplied = false;
    bool m_controlClick = false;  // the left button is down as the right one
    unsigned m_buttons = 0;       // bit n: button n is down
    NSPoint m_pointer{-1, -1};
    bool m_pen = false;           // the engine was last told of a pen
    bool m_warped = false;       // the next relative motion has our own warp in it
    CursorShape m_cursorShape = CursorShape::Default;

    // Text
    bool m_textOn = false;
    NSRect m_caret{};

    bool m_clickThrough = false;
    std::vector<WindowRect> m_inputRegion;
    id m_pointerMonitor = nil;
    NSInteger m_attention = 0;
};

}  // namespace bro::platform
