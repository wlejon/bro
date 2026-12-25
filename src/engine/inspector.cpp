// The DOM inspector panel's state and the tree it shows (inspector.h).
#include "engine/inspector.h"
#include "engine/engine.h"
#include "engine/menu_bar.h"
#include "dom/document.h"
#include "dom/element.h"

#include <cstdio>
#include <functional>
#include <string>
#include <utility>

namespace bro::engine {

namespace {

void appendJsonString(const std::string& s, std::string& out) {
    out += '"';
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out += c;
                }
        }
    }
    out += '"';
}

// One inspector node, minus its children: the shape system/inspector.html
// walks. `id` is the per-fetch number selectById resolves.
void appendInspectorNode(int id, dom::Element* el, bool hasChildren, std::string& out) {
    out += "{\"id\":" + std::to_string(id);
    out += ",\"tag\":"; appendJsonString(el->tagName(), out);
    out += ",\"idAttr\":"; appendJsonString(el->getAttribute("id"), out);
    out += ",\"classes\":"; appendJsonString(el->getAttribute("class"), out);
    out += ",\"hasChildren\":"; out += hasChildren ? "true" : "false";
}

// `el` is in the app document's tree (not detached, not another document's).
bool inAppTree(Engine& engine, dom::Element* el) {
    dom::Document* doc = engine.document();
    dom::Element* root = doc ? doc->documentElement() : nullptr;
    for (; el; el = el->parentElement())
        if (el == root) return true;
    return false;
}

} // namespace

Inspector::Inspector(Engine& engine) : engine_(engine) {}

void Inspector::toggle() {
    visible_ = !visible_;
    if (!visible_) {
        pickerMode_ = false;
        pickerHover_.reset();
    }
    // View → Inspector shows a checkmark while the panel is open.
    MenuBar& menu = engine_.menuBar();
    if (auto* item = menu.find("__system.inspector")) {
        item->checked = visible_;
        menu.dirty = true;
        engine_.onMenuChanged();
    }
    // Lay the app document out into its new content area.
    engine_.handleResize(engine_.viewportWidth(), engine_.viewportHeight());
    engine_.systemPanels().notify("inspector", "__onInspectorChanged");
}

void Inspector::setDock(InspectorDock dock) {
    if (dock_ == dock) return;
    dock_ = dock;
    if (visible_) engine_.handleResize(engine_.viewportWidth(), engine_.viewportHeight());
    engine_.systemPanels().markDirty();
}

void Inspector::setSize(int sizePx) {
    if (sizePx < 120) sizePx = 120;
    if (dock_ == InspectorDock::Right) width_ = sizePx;
    else height_ = sizePx;
    if (visible_) engine_.handleResize(engine_.viewportWidth(), engine_.viewportHeight());
    engine_.systemPanels().markDirty();
}

void Inspector::setPickerMode(bool on) {
    pickerMode_ = on;
    if (!on) pickerHover_.reset();
    engine_.systemPanels().markDirty();
}

void Inspector::setPickerHover(dom::Element* el) {
    if (el) pickerHover_.assign(el->document(), el);
    else pickerHover_.reset();
}

void Inspector::pick(dom::Element* el) {
    if (el) selected_.assign(el->document(), el);
    else selected_.reset();
    engine_.systemPanels().markDirty();
}

void Inspector::setHighlight(dom::Element* el) {
    if (el) highlight_.assign(el->document(), el);
    else highlight_.reset();
    if (engine_.document()) engine_.document()->markPaintDirty();
}

void Inspector::setLayoutOverlays(const std::string& kind, const std::vector<dom::Element*>& containers) {
    std::vector<dom::ElementHandle> held;
    for (dom::Element* el : containers) held.emplace_back(el->document(), el);
    if (held.empty()) layoutOverlays_.erase(kind);
    else layoutOverlays_[kind] = std::move(held);
    if (engine_.document()) engine_.document()->markPaintDirty();
}

std::vector<dom::Element*> Inspector::layoutOverlays() const {
    std::vector<dom::Element*> out;
    for (const auto& [kind, held] : layoutOverlays_)
        for (const dom::ElementHandle& h : held)
            if (dom::Element* el = h.get()) out.push_back(el);
    return out;
}

void Inspector::forgetElements() {
    layoutOverlays_.clear();
    highlight_.reset();
    selected_.reset();
    pickerHover_.reset();
    nodes_.clear();
}

int Inspector::idFor(dom::Element* el) {
    const int id = nextId_++;
    nodes_[id].assign(el->document(), el);
    return id;
}

std::string Inspector::appTreeJson(int maxDepth) {
    nodes_.clear();
    nextId_ = 0;
    dom::Document* doc = engine_.document();
    dom::Element* root = doc ? doc->documentElement() : nullptr;
    if (!root) return "null";
    std::string out;
    std::function<void(dom::Element*, int)> walk = [&](dom::Element* el, int depth) {
        const int id = idFor(el);
        auto kids = el->children();
        appendInspectorNode(id, el, !kids.empty(), out);
        if ((maxDepth < 0 || depth < maxDepth) && !kids.empty()) {
            out += ",\"children\":[";
            bool first = true;
            for (auto* k : kids) {
                if (!k) continue;
                if (!first) out += ',';
                first = false;
                walk(k, depth + 1);
            }
            out += ']';
        }
        out += '}';
    };
    walk(root, 0);
    return out;
}

std::string Inspector::childrenJson(int parentId) {
    auto it = nodes_.find(parentId);
    dom::Element* parent = it == nodes_.end() ? nullptr : it->second.get();
    if (!parent || !inAppTree(engine_, parent)) return "[]";
    std::string out = "[";
    bool first = true;
    for (auto* k : parent->children()) {
        if (!k) continue;
        if (!first) out += ',';
        first = false;
        appendInspectorNode(idFor(k), k, !k->children().empty(), out);
        out += '}';
    }
    out += ']';
    return out;
}

std::string Inspector::selectedJson() {
    dom::Element* el = selected_.get();
    if (!el || !inAppTree(engine_, el)) {
        selected_.reset();
        return "null";
    }
    // The id the last fetch gave it, if any, so the panel keeps its row
    // highlighted across fetches.
    int id = -1;
    for (auto& [k, h] : nodes_) {
        if (h.get() == el) { id = k; break; }
    }
    std::string out;
    appendInspectorNode(id, el, !el->children().empty(), out);
    out += '}';
    return out;
}

void Inspector::selectById(int id) {
    auto it = nodes_.find(id);
    dom::Element* el = it == nodes_.end() ? nullptr : it->second.get();
    if (!el || !inAppTree(engine_, el)) return;
    selected_.assign(el->document(), el);
    engine_.systemPanels().markDirty();
}

} // namespace bro::engine
