#pragma once
// The DOM inspector panel's state (system/inspector.html shows it): open or
// not, where it docks and how big, the element selected and the one the
// picker is over, and the per-fetch node ids the panel's tree rows name.
// Elements are held by handle, so one the page frees reads as gone.

#include "dom/node_handle.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace bro::dom { class Element; }

namespace bro::engine {

class Engine;

enum class InspectorDock { Right, Bottom };

class Inspector {
public:
    explicit Inspector(Engine& engine);

    bool visible() const { return visible_; }
    InspectorDock dock() const { return dock_; }
    int width() const { return width_; }    // docked right
    int height() const { return height_; }  // docked at the bottom
    bool pickerMode() const { return pickerMode_; }
    dom::Element* selected() const { return selected_.get(); }
    dom::Element* pickerHover() const { return pickerHover_.get(); }
    // What the overlay outlines: the picker's element while picking, else
    // the selection.
    dom::Element* highlighted() const {
        dom::Element* hover = pickerMode_ ? pickerHover_.get() : nullptr;
        return hover ? hover : selected_.get();
    }

    // An element a DevTools client asked to have outlined (src/cdp), with the
    // panel open or not; null takes it off.
    void setHighlight(dom::Element* el);
    // What the page is drawn with an outline around now, if anything.
    dom::Element* outlined() const {
        dom::Element* asked = highlight_.get();
        return asked ? asked : visible_ ? highlighted() : nullptr;
    }

    // Containers whose layout the client asked to see over the page, of one
    // kind ("grid", "flex"): these in place of those before.
    void setLayoutOverlays(const std::string& kind, const std::vector<dom::Element*>& containers);
    // The ones there still are, of every kind.
    std::vector<dom::Element*> layoutOverlays() const;

    // Open or close it (View > Inspector); the app's content area resizes.
    void toggle();
    void setDock(InspectorDock dock);
    void setSize(int sizePx);  // the docked edge's extent, at least 120 px
    void setPickerMode(bool on);
    void setPickerHover(dom::Element* el);
    void pick(dom::Element* el);
    // The app document is being replaced (reload): nothing stays selected.
    void forgetElements();

    // The panel's tree, as JSON: the app document to `maxDepth` (-1 all), an
    // element's children, and the selection. Each element listed gets an id
    // for this fetch, which selectById resolves.
    std::string appTreeJson(int maxDepth);
    std::string childrenJson(int parentId);
    std::string selectedJson();
    void selectById(int id);

private:
    int idFor(dom::Element* el);

    Engine& engine_;
    bool visible_ = false;
    InspectorDock dock_ = InspectorDock::Right;
    int width_ = 320;
    int height_ = 280;
    bool pickerMode_ = false;
    dom::ElementHandle selected_;
    dom::ElementHandle pickerHover_;
    dom::ElementHandle highlight_;
    std::unordered_map<std::string, std::vector<dom::ElementHandle>> layoutOverlays_;
    std::unordered_map<int, dom::ElementHandle> nodes_;
    int nextId_ = 0;
};

} // namespace bro::engine
