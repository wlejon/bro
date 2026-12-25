// A page's drag leaving the window. When dragstart goes through, what its
// handlers put in the drag data store is offered to the window system
// (Window::startDrag) with a small label for its picture, and from then on
// the window system carries the drag: pointer events stop, and the drag is
// followed through EventLoop's onOwnDrag* reports instead — over this window
// it goes on as the page's drag (dragenter/dragover/drop in the page, with
// the page's own data), dropped on another application it ends with dragend
// and the effect that application took. Where the window system cannot
// carry it, the drag stays inside the page as before.
#include "engine/engine.h"
#include "gfx/canvas.h"
#include "engine/engine_impl.h"
#include "dom/drag_data_store.h"
#include "platform/window.h"
#include "render/drawing.h"


#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

namespace bro::engine {

namespace {

// Cuts `s` to at most `max` bytes without splitting a UTF-8 sequence.
std::string utf8Prefix(const std::string& s, size_t max) {
    if (s.size() <= max) return s;
    size_t n = max;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    return s.substr(0, n) + "\xE2\x80\xA6";  // …
}

std::string firstLine(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == '\n' || s[a] == '\r' || s[a] == ' ' || s[a] == '\t')) ++a;
    size_t b = s.find_first_of("\r\n", a);
    return s.substr(a, b == std::string::npos ? std::string::npos : b - a);
}

// What the drag picture says: a dragged file's name, else the text.
std::string dragLabel(const dom::DragDataStore& store) {
    if (auto it = store.data.find("text/uri-list"); it != store.data.end()) {
        std::string uri;
        size_t pos = 0;
        while (pos < it->second.size()) {
            size_t end = it->second.find_first_of("\r\n", pos);
            std::string line = it->second.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            pos = end == std::string::npos ? it->second.size() : end + 1;
            if (!line.empty() && line[0] != '#') {
                uri = line;
                break;
            }
        }
        if (!uri.empty()) {
            while (!uri.empty() && uri.back() == '/') uri.pop_back();
            size_t slash = uri.find_last_of('/');
            std::string name = slash == std::string::npos ? uri : uri.substr(slash + 1);
            return utf8Prefix(name.empty() ? uri : name, 48);
        }
    }
    if (auto it = store.data.find("text/plain"); it != store.data.end())
        return utf8Prefix(firstLine(it->second), 48);
    return store.data.empty() ? std::string() : utf8Prefix(store.data.begin()->first, 48);
}

// A rounded label with `text`, premultiplied BGRA.
void renderDragIcon(const std::string& text, platform::DragSource& out) {
    render::Lettering font("sans-serif", 13.0f);
    const gfx::FontMetrics m = font.metrics();
    const int padX = 10, h = 26;
    const int w = std::clamp(static_cast<int>(std::ceil(font.width(text))) + 2 * padX, 24, 360);
    render::Drawing icon(w, h);
    gfx::Canvas& c = icon.canvas();
    gfx::Paint bg;
    bg.color = gfx::Color::rgba8(32, 40, 52, 230);
    c.drawRRect(gfx::RRect::make({0, 0, static_cast<float>(w), static_cast<float>(h)}, 6, 6), bg);
    gfx::Paint border;
    border.stroke = gfx::Stroke{};
    border.color = gfx::Color::rgba8(120, 160, 220, 160);
    c.drawRRect(gfx::RRect::make({0.5f, 0.5f, w - 0.5f, h - 0.5f}, 6, 6), border);
    const float baseline = (h - (m.descent - m.ascent)) / 2.0f - m.ascent;
    c.save();
    c.clipRect({static_cast<float>(padX - 2), 0, static_cast<float>(w - padX + 2), static_cast<float>(h)});
    font.draw(c, text, static_cast<float>(padX), baseline, {1, 1, 1, 1});
    c.restore();
    out.iconBgra = render::bgraOf(*icon.finish());
    out.iconWidth = w;
    out.iconHeight = h;
    // Below and to the right of the pointer, clear of the cursor.
    out.hotX = -14;
    out.hotY = -14;
}

}  // namespace

void Engine::beginNativeDrag() {
    impl_->input_.nativeDrag = false;
    // A shell host (DRM, or its headless stand-in) is the window system:
    // its compositor carries the drag to the client windows.
    const bool toClients = !shellCompositorSocket().empty();
    if (!toClients && (impl_->displayMode_ != DisplayMode::Windowed || !impl_->window_)) return;
    const dom::DragDataStore& store = dom::dragDataStore();
    if (store.data.empty()) return;  // nothing another application could take

    std::string allowed = store.effectAllowed;
    for (char& ch : allowed) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    platform::DragSource drag;
    if (allowed == "none") return;
    drag.allowCopy = allowed != "move" && allowed != "linkmove";
    drag.allowMove = allowed == "move" || allowed == "linkmove" || allowed == "copymove" || allowed == "all" ||
                     allowed == "uninitialized";

    // Files (a URI list) first, then text under every name it goes by, then
    // whatever else the page set, as it set it.
    if (auto it = store.data.find("text/uri-list"); it != store.data.end())
        drag.data.emplace_back("text/uri-list", it->second);
    if (auto it = store.data.find("text/plain"); it != store.data.end()) {
        for (const char* name : {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "TEXT", "STRING"})
            drag.data.emplace_back(name, it->second);
    }
    std::vector<std::string> rest;
    for (const auto& [fmt, value] : store.data)
        if (fmt != "text/uri-list" && fmt != "text/plain") rest.push_back(fmt);
    std::sort(rest.begin(), rest.end());
    for (const auto& fmt : rest) drag.data.emplace_back(fmt, store.data.at(fmt));

    renderDragIcon(dragLabel(store), drag);
    impl_->input_.nativeDrag = toClients ? impl_->startShellDrag(drag) : (impl_->window_ ? impl_->window_->startDrag(drag) : false);
}

void Engine::handleOwnDragMotion(float x, float y) {
    if (!impl_->input_.nativeDrag || !impl_->document_) return;
    impl_->input_.lastMouseX = x;
    impl_->input_.lastMouseY = y;
    const float docX = x, docY = y - static_cast<float>(contentTop()) + impl_->scrollY_;
    dom::Element* target = hitTest(docX, docY);
    impl_->input_.dragDrop.update(target, x, y, impl_->input_.pressedButtons | 1);
}

void Engine::handleOwnDragLeave() {
    if (!impl_->input_.nativeDrag) return;
    impl_->input_.dragDrop.leaveWindow(impl_->input_.lastMouseX, impl_->input_.lastMouseY);
}

void Engine::handleOwnDragDrop(float x, float y) {
    if (!impl_->input_.nativeDrag) return;
    handleOwnDragMotion(x, y);
    // The button came up over the page: the page's own drop, then dragend,
    // as for a drag that never left (handleMouseUp ends the page's drag).
    handleMouseUp(x, y, 1);
}

void Engine::handleOwnDragEnd(const std::string& action) {
    if (!impl_->input_.nativeDrag) return;
    impl_->input_.nativeDrag = false;
    if (!impl_->input_.dragDrop.dragging()) return;  // dropped on this window: already over
    // Over somewhere else: dragend says what that application did with it.
    impl_->input_.dragDrop.leaveWindow(impl_->input_.lastMouseX, impl_->input_.lastMouseY);
    dom::dragDataStore().dropEffect = action;
    if (action == "move" && impl_->input_.dragDrop.ofSelection()) impl_->deleteDragged();
    handleMouseUp(impl_->input_.lastMouseX, impl_->input_.lastMouseY, 1);
}

void Engine::interceptDrags(bool on) { impl_->input_.dragDrop.setHolding(on); }
bool Engine::takeHeldDrag() { return impl_->input_.dragDrop.takeHeld(); }
bool Engine::dragHeld() const { return impl_->input_.dragDrop.held(); }

void Engine::holdOutsideDrag(const std::vector<std::pair<std::string, std::string>>& items) {
    impl_->input_.dragDrop.holdOutside();
    dom::DragDataStore& store = dom::dragDataStore();
    store.reset();
    for (const auto& [mime, text] : items) store.data[mime] = text;
}

void Engine::moveHeldDrag(float x, float y) {
    if (!dragHeld() || !impl_->document_) return;
    impl_->input_.lastMouseX = x;
    impl_->input_.lastMouseY = y;
    impl_->input_.dragDrop.carry(hitTest(x, y - static_cast<float>(contentTop()) + impl_->scrollY_), x, y);
}

void Engine::dropHeldDrag(float x, float y) {
    if (!dragHeld() || !impl_->document_) return;
    if (hitTest(x, y - static_cast<float>(contentTop()) + impl_->scrollY_) != impl_->input_.dragDrop.over())
        moveHeldDrag(x, y);
    // As the button coming up over the page: drop, then dragend.
    if (dragHeld()) handleMouseUp(x, y, 1);
}

void Engine::cancelHeldDrag() {
    if (!dragHeld()) return;
    impl_->input_.dragDrop.cancel();
    impl_->markAppBaseDirty();
}

}  // namespace bro::engine
