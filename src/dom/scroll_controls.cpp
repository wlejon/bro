#include "dom/scroll_controls.h"

#include "css/cascade.h"
#include "dom/document.h"
#include "dom/document_internal.h"
#include "dom/element_geometry.h"
#include "dom/element_ref_adapter.h"
#include "dom/element_scroll.h"
#include "dom/node_handle.h"
#include "dom/scroll_motion.h"
#include "dom/shadow_root.h"
#include "dom/text_node.h"
#include "layout/counter_style.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace bro::dom {

namespace {

using htmlayout::css::Cascade;
using htmlayout::css::ComputedStyle;

const std::string kSlot = "scrollControls";
constexpr const char* kSides[] = {"block-start", "inline-start", "inline-end", "block-end"};
constexpr float kPage = 0.85f;   // of the scrollport, what a button scrolls by

struct Marker {
    ElementHandle item;
    Element* box = nullptr;
};

// The boxes of one scroller.
struct Controls {
    ShadowRoot* root = nullptr;
    Element* buttons[4] = {};
    Element* group = nullptr;
    bool groupFirst = false;
    std::vector<Marker> markers;
    ElementHandle current;           // an item
    // The item a marker was clicked for stays current until its scroll has
    // come to (toX, toY) and another has begun.
    bool pinned = false, arrived = false;
    float toX = 0, toY = 0, left = 0;

    Controls() { g_scrollControls.fetch_add(1, std::memory_order_relaxed); }
    ~Controls() { g_scrollControls.fetch_sub(1, std::memory_order_relaxed); }
    Controls(const Controls&) = delete;
    Controls& operator=(const Controls&) = delete;
};

// The links in one element with `scroll-target-group: auto`.
struct LinkGroup {
    struct Link { ElementHandle link, target; };
    std::vector<Link> links;
    ElementHandle current;           // a link
};

struct All {
    std::unordered_map<const Element*, std::unique_ptr<Controls>> scrollers;
    std::unordered_map<const Element*, LinkGroup> groups;
};

All* allOf(const Document* doc) {
    if (!doc) return nullptr;
    auto& slots = const_cast<Document*>(doc)->hostSlots();
    if (slots.empty()) return nullptr;
    const auto it = slots.find(kSlot);
    return it == slots.end() ? nullptr : static_cast<All*>(it->second.get());
}

All& ensureAll(Document& doc) {
    if (All* all = allOf(&doc)) return *all;
    auto made = std::make_shared<All>();
    doc.hostSlots()[kSlot] = made;
    return *made;
}

Controls* controlsOf(const Element* scroller) {
    if (!scroller || !scrollControlsInUse()) return nullptr;
    All* all = allOf(scroller->document());
    if (!all) return nullptr;
    const auto it = all->scrollers.find(scroller);
    return it == all->scrollers.end() ? nullptr : it->second.get();
}

std::string valueOf(const ComputedStyle& style, const char* name) {
    const auto it = style.find(name);
    return it == style.end() ? std::string() : it->second;
}

bool isScroller(const Element* el) {
    for (const bool horizontal : {false, true}) {
        const std::string ov = usedOverflow(el->computedStyle(), horizontal);
        if (ov == "auto" || ov == "scroll" || ov == "hidden") return true;
    }
    return false;
}

bool isViewportElement(const Element* el) {
    const Document* doc = el->document();
    return !doc || el == doc->documentElement() || el == doc->body();
}

bool isDisplayNone(const ComputedStyle& style) { return valueOf(style, "display") == "none"; }

// "before" or "after" for a scroller with a ::scroll-marker-group, else "".
std::string groupSide(const Element* el) {
    const auto it = el->computedStyle().find("scroll-marker-group");
    if (it == el->computedStyle().end()) return {};
    const std::string side = it->second.substr(0, it->second.find(' '));
    if ((side != "before" && side != "after") || isViewportElement(el) || !isScroller(el) || isDisplayNone(el->computedStyle()))
        return {};
    return side;
}

using Counters = std::unordered_map<std::string, long>;

bool countsIn(const std::string& content) {
    return content.find("counter(") != std::string::npos || content.find("counters(") != std::string::npos;
}

// `counter-reset`, `counter-set` or `counter-increment` done to `counters`.
void count(const ComputedStyle& style, const char* property, long unsaid, bool adds, Counters& counters) {
    const auto it = style.find(property);
    if (it == style.end() || it->second.empty() || it->second == "none") return;
    std::istringstream in(it->second);
    std::string name, word;
    const auto put = [&](long by) {
        if (!name.empty()) counters[name] = adds ? counters[name] + by : by;
        name.clear();
    };
    while (in >> word) {
        char* end = nullptr;
        const long n = std::strtol(word.c_str(), &end, 10);
        if (*end == '\0') {
            put(n);
        } else {
            put(unsaid);
            name = word;
        }
    }
    put(unsaid);
}

void count(const ComputedStyle& style, Counters& counters) {
    count(style, "counter-reset", 0, false, counters);
    count(style, "counter-increment", 1, true, counters);
    count(style, "counter-set", 0, false, counters);
}

// The text a `content` of strings, attr()s and counters stands for.
std::string contentText(const std::string& content, const Element* owner, const Counters& counters = {}) {
    std::string out;
    for (size_t i = 0; i < content.size();) {
        const char c = content[i];
        if (c == '/') break;   // its alternative text follows
        if (c == '"' || c == '\'') {
            for (++i; i < content.size() && content[i] != c; ++i) {
                if (content[i] == '\\' && i + 1 < content.size()) ++i;
                out += content[i];
            }
            ++i;
        } else if (content.compare(i, 5, "attr(") == 0) {
            const size_t end = std::min(content.find(')', i), content.size());
            std::string name = content.substr(i + 5, end - i - 5);
            std::erase(name, ' ');
            out += owner->getAttribute(name);
            i = end + 1;
        } else if (content.compare(i, 8, "counter(") == 0 || content.compare(i, 9, "counters(") == 0) {
            // counter(name, style) or counters(name, "separator", style)
            const bool nested = content[i + 7] == 's';
            const size_t from = i + (nested ? 9 : 8), end = std::min(content.find(')', from), content.size());
            const std::string args = content.substr(from, end - from);
            const size_t comma = std::min(args.find(','), args.size());
            std::string name = args.substr(0, comma), style;
            std::erase(name, ' ');
            if (const size_t last = args.rfind(','); last != std::string::npos && (!nested || last != comma))
                style = args.substr(last + 1);
            std::erase(style, ' ');
            const auto value = counters.find(name);
            out += htmlayout::layout::counterText(value == counters.end() ? 0 : static_cast<int>(value->second), style);
            i = end + 1;
        } else {
            ++i;
        }
    }
    return out;
}

// Whether a style resolved without a box makes one.
bool makesBox(const ComputedStyle& style) {
    if (style.empty() || isDisplayNone(style)) return false;
    const std::string content = valueOf(style, "content");
    return !content.empty() && content != "none" && content != "normal";
}

Element* makeBox(Document& doc, const char* name, const char* role) {
    Element* box = doc.createElement(name);
    if (role) {
        box->setAttribute("role", role);
        box->setAttribute("tabindex", "0");
        box->appendChild(doc.createTextNode(""));
    }
    return box;
}

void dropBox(Document& doc, Element*& box) {
    if (!box) return;
    if (Node* parent = box->parentNode()) parent->removeChild(box);
    doc.freeNode(box);
    box = nullptr;
}

void setText(Element* box, const std::string& text) {
    // (A group's children are its markers.)
    if (box->childNodes().empty() || box->childNodes().front()->nodeType() != NodeType::Text) return;
    auto* node = static_cast<TextNode*>(box->childNodes().front());
    if (node->data() == text) return;
    node->setData(text);
    box->markStructureDirty();   // an empty text has no layout node
}

void setStyle(Document& doc, Element* box, ComputedStyle style, const ComputedStyle& parent) {
    doc.finishComputedStyle(box, style, &parent);
    const ComputedStyle& was = box->computedStyle();
    const bool first = was.empty();
    if (!first && was.inheritedVars == style.inheritedVars &&
        static_cast<const htmlayout::css::StyleMap&>(was) == static_cast<const htmlayout::css::StyleMap&>(style))
        return;
    const bool moved = first || classifyStyleChange(was, style, /*wantLayout=*/true).layoutAffecting;
    const bool hit = !moved && hitTransformChanged(was, style);
    box->setComputedStyle(std::move(style));
    if (moved) box->markLayoutDirty();
    else if (hit) box->markHitBoundsDirty();
}

ComputedStyle pseudoStyle(Document& doc, Element* owner, const std::string& name, const ComputedStyle& over) {
    return doc.cascade().resolvePseudo(*ElementRefAdapter::getOrCreate(owner), name, over);
}

void styleBox(Document& doc, Element* box, Element* owner, const std::string& name, const ComputedStyle& over,
              std::vector<std::pair<std::string, std::string>> defaults) {
    const Cascade::PseudoBox made{ElementRefAdapter::getOrCreate(box), std::move(defaults)};
    ComputedStyle style = doc.cascade().resolvePseudo(*ElementRefAdapter::getOrCreate(owner), name, over, &made);
    const std::string content = valueOf(style, "content");
    if (!countsIn(content)) setText(box, contentText(content, owner));
    setStyle(doc, box, std::move(style), over);
}

// What the elements in `parent` count, in tree order, and at each marked one
// its marker's text. A marker counts on from the ones before it, and reads
// what none of them counts as its item has it.
void countMarkers(Element* parent, Counters& inTree, Counters& inGroup, const Controls& c, size_t& next) {
    for (Node* n : parent->childNodes()) {
        if (n->nodeType() != NodeType::Element) continue;
        auto* el = static_cast<Element*>(n);
        if (isDisplayNone(el->computedStyle())) continue;
        count(el->computedStyle(), inTree);
        if (next < c.markers.size() && c.markers[next].item.get() == el) {
            Element* box = c.markers[next++].box;
            count(box->computedStyle(), inGroup);
            Counters all = inGroup;
            all.insert(inTree.begin(), inTree.end());
            const std::string content = valueOf(box->computedStyle(), "content");
            if (countsIn(content)) setText(box, contentText(content, el, all));
        }
        countMarkers(el, inTree, inGroup, c, next);
    }
}

void styleControls(Document& doc, Element* scroller, Controls& c) {
    const ComputedStyle& over = scroller->computedStyle();
    for (int i = 0; i < 4; ++i) {
        if (!c.buttons[i]) continue;
        styleBox(doc, c.buttons[i], scroller, std::string("scroll-button(") + kSides[i] + ")", over,
                 {{"display", "inline-block"}, {"box-sizing", "border-box"}, {"text-align", "center"}, {"cursor", "default"},
                  {"padding-top", "1px"}, {"padding-bottom", "1px"}, {"padding-left", "6px"}, {"padding-right", "6px"},
                  {"border-top-width", "1px"}, {"border-right-width", "1px"}, {"border-bottom-width", "1px"}, {"border-left-width", "1px"},
                  {"border-top-style", "solid"}, {"border-right-style", "solid"}, {"border-bottom-style", "solid"}, {"border-left-style", "solid"},
                  {"border-top-color", "buttonborder"}, {"border-right-color", "buttonborder"},
                  {"border-bottom-color", "buttonborder"}, {"border-left-color", "buttonborder"},
                  {"background-color", "buttonface"},
                  {"color", c.buttons[i]->hasAttribute("disabled") ? "graytext" : "buttontext"}});
    }
    if (!c.group) return;
    styleBox(doc, c.group, scroller, "scroll-marker-group", over, {{"display", "block"}});
    for (const Marker& m : c.markers)
        if (Element* item = m.item.get()) styleBox(doc, m.box, item, "scroll-marker", c.group->computedStyle(), {{"display", "inline"}});
    if (std::none_of(c.markers.begin(), c.markers.end(), [](const Marker& m) { return countsIn(valueOf(m.box->computedStyle(), "content")); }))
        return;
    Counters inTree, inGroup;
    count(over, inTree);
    count(c.group->computedStyle(), inGroup);
    size_t next = 0;
    countMarkers(scroller, inTree, inGroup, c, next);
}

// The elements in `scroller` that have a ::scroll-marker, in tree order. What
// is in a scroller with a group of its own has them there.
void collectItems(Document& doc, Element* parent, const ComputedStyle& over, std::vector<Element*>& out) {
    for (Node* n : parent->childNodes()) {
        if (n->nodeType() != NodeType::Element) continue;
        auto* el = static_cast<Element*>(n);
        if (isDisplayNone(el->computedStyle())) continue;
        if (makesBox(pseudoStyle(doc, el, "scroll-marker", over))) out.push_back(el);
        if (groupSide(el).empty()) collectItems(doc, el, over, out);
    }
}

void setMarkers(Document& doc, Controls& c, const std::vector<Element*>& items) {
    const bool same = items.size() == c.markers.size() &&
                      std::equal(items.begin(), items.end(), c.markers.begin(),
                                 [](Element* item, const Marker& m) { return m.item.get() == item; });
    if (same) return;
    std::vector<Marker> old = std::exchange(c.markers, {});
    for (Element* item : items) {
        const auto was = std::find_if(old.begin(), old.end(), [&](const Marker& m) { return m.box && m.item.get() == item; });
        Element* box = nullptr;
        if (was != old.end()) {
            std::swap(box, was->box);
            c.group->removeChild(box);
        } else {
            box = makeBox(doc, "::scroll-marker", "link");
        }
        c.group->appendChild(box);
        c.markers.push_back({ElementHandle(&doc, item), box});
    }
    for (Marker& m : old) dropBox(doc, m.box);
}

// Whether `c` has a marker for its current item.
bool hasCurrent(const Controls& c) {
    const Element* at = c.current.get();
    return at && std::any_of(c.markers.begin(), c.markers.end(), [&](const Marker& m) { return m.item.get() == at; });
}

// Makes and drops the boxes of `scroller` as the rules now have it.
void remake(Document& doc, Element* scroller) {
    const ComputedStyle& over = scroller->computedStyle();
    bool wanted[4] = {};
    bool any = false;
    if (doc.cascade().hasPseudoElementRules("scroll-button") && !isViewportElement(scroller) && !isDisplayNone(over)) {
        for (int i = 0; i < 4; ++i) {
            wanted[i] = makesBox(pseudoStyle(doc, scroller, std::string("scroll-button(") + kSides[i] + ")", over));
            any = any || wanted[i];
        }
    }
    const std::string side = groupSide(scroller);
    Controls* c = controlsOf(scroller);
    if (!any && side.empty()) {
        if (c) {
            forgetScrollControls(doc, scroller);
            doc.markStructureDirty();
        }
        return;
    }
    if (!c) {
        auto& slot = ensureAll(doc).scrollers[scroller];
        slot = std::make_unique<Controls>();
        c = slot.get();
        c->root = doc.allocateShadowRoot(scroller, ShadowRoot::Mode::Closed);
        c->root->options().beside = true;
    }
    for (int i = 0; i < 4; ++i) {
        if (wanted[i] && !c->buttons[i]) {
            c->buttons[i] = makeBox(doc, "::scroll-button", "button");
            // Until a layout says how far it scrolls, it is at its start.
            if (i < 2) c->buttons[i]->setAttribute("disabled", "");
            c->root->appendChild(c->buttons[i]);
        } else if (!wanted[i]) {
            dropBox(doc, c->buttons[i]);
        }
    }
    if (side.empty()) {
        c->markers.clear();
        c->current.reset();
        c->pinned = false;
        dropBox(doc, c->group);
        return;
    }
    if (!c->group) {
        c->group = makeBox(doc, "::scroll-marker-group", nullptr);
        c->root->appendChild(c->group);
    }
    if (c->groupFirst != (side == "before")) {
        c->groupFirst = side == "before";
        doc.markStructureDirty();
    }
    const Cascade::PseudoBox made{ElementRefAdapter::getOrCreate(c->group), {{"display", "block"}}};
    setStyle(doc, c->group,
             doc.cascade().resolvePseudo(*ElementRefAdapter::getOrCreate(scroller), "scroll-marker-group", over, &made), over);
    std::vector<Element*> items;
    if (doc.cascade().hasPseudoElementRules("scroll-marker")) collectItems(doc, scroller, c->group->computedStyle(), items);
    setMarkers(doc, *c, items);
    if (!hasCurrent(*c)) {
        c->pinned = false;
        c->current.assign(&doc, items.empty() ? nullptr : items.front());
    }
}

// --- which one is current -------------------------------------------------

// Of a scroller, on one axis; one that scrolls back from 0 is measured that way.
struct Extent {
    float now = 0, max = 0, view = 0;
    bool back = false;
};

Extent extentOf(const Element* scroller, bool horizontal, float view) {
    const ScrollRange range = scrollRangeOf(scroller, horizontal);
    const float now = horizontal ? clampedScrollLeftOf(scroller) : clampedScrollTopOf(scroller);
    const bool back = range.min < 0;
    return {back ? -now : now, range.length(), view, back};
}

// The offsets that bring each target to the start, made ones that can be
// scrolled to: what lies past the end is spread over the last of the range.
void makeReachable(std::vector<float>& at, const Extent& r) {
    float last = 0;
    for (float& v : at) {
        v = r.max > 0 ? std::max(v, 0.0f) : 0.0f;
        last = std::max(last, v);
    }
    if (last <= r.max) return;
    const float from = std::max(0.0f, r.max - r.view / 8);
    for (float& v : at)
        if (v > from) v = from + (v - from) * (r.max - from) / (last - from);
}

// Of `among`, the targets at the furthest offset not past where it is
// scrolled to, or the nearest ones when all are.
void keepReached(std::vector<size_t>& among, const std::vector<float>& at, float now) {
    float best = 0;
    bool found = false;
    for (const size_t i : among)
        if (at[i] <= now + 1 && (!found || at[i] > best)) { best = at[i]; found = true; }
    if (!found)
        for (const size_t i : among)
            if (!found || at[i] < best) { best = at[i]; found = true; }
    std::erase_if(among, [&](size_t i) { return std::abs(at[i] - best) >= 1; });
}

AbsolutePoint startOf(const Element* target, const Element* scroller, const AbsoluteRect& view) {
    const AbsoluteRect box = absoluteBorderBox(target);
    const ScrollInsets margin = scrollInsets(target, "scroll-margin-", 0, 0);
    const Element* padded = scroller ? scroller : target->document()->documentElement();
    const ScrollInsets pad = scrollInsets(padded, "scroll-padding-", view.width, view.height);
    const float x = scroller ? scroller->scrollLeftValue() : 0.0f, y = scroller ? scroller->scrollTopValue() : 0.0f;
    return {box.x - margin.l - pad.l - view.x + x, box.y - margin.t - pad.t - view.y + y};
}

// Which of `targets` (some may be null) is current in `scroller` (null: the
// viewport), or -1.
int currentOf(const Document& doc, const Element* scroller, const std::vector<Element*>& targets) {
    AbsoluteRect view;
    Extent rx, ry;
    if (scroller) {
        view = absoluteContentBox(scroller);
        rx = extentOf(scroller, true, view.width);
        ry = extentOf(scroller, false, view.height);
    } else {
        const auto& box = doc.documentElement()->layoutBox();
        float height = box.marginBox().height;
        if (box.scrollBounds.width >= 0) height = std::max(height, box.scrollBounds.y + box.scrollBounds.height);
        view = {0, 0, doc.layoutViewportWidth(), doc.layoutViewportHeight()};
        ry = {doc.viewportScrollY(), std::max(0.0f, height - view.height), view.height};
    }
    std::vector<size_t> among;
    std::vector<float> xs(targets.size()), ys(targets.size());
    for (size_t i = 0; i < targets.size(); ++i) {
        if (!targets[i]) continue;
        const AbsolutePoint p = startOf(targets[i], scroller, view);
        xs[i] = rx.back ? -p.x : p.x;
        ys[i] = ry.back ? -p.y : p.y;
        among.push_back(i);
    }
    if (among.empty()) return -1;
    makeReachable(xs, rx);
    makeReachable(ys, ry);
    keepReached(among, ys, ry.now);
    keepReached(among, xs, rx.now);
    return static_cast<int>(among.front());
}

// The two axes a button's side is on: whether it is the vertical one, and
// whether it goes on (to the end) or back.
bool scrollsVertically(const Element* scroller, int side) {
    const std::string mode = valueOf(scroller->computedStyle(), "writing-mode");
    const bool vertical = mode.starts_with("vertical") || mode.starts_with("sideways");
    return (side == 0 || side == 3) != vertical;
}
bool scrollsOn(int side) { return side >= 2; }

bool settleButtons(const Element* scroller, Controls& c) {
    bool changed = false;
    for (int i = 0; i < 4; ++i) {
        Element* button = c.buttons[i];
        if (!button) continue;
        const bool vertical = scrollsVertically(scroller, i);
        const ScrollRange range = isScroller(scroller) ? scrollRangeOf(scroller, !vertical) : ScrollRange{};
        const float now = vertical ? clampedScrollTopOf(scroller) : clampedScrollLeftOf(scroller);
        const bool disabled = scrollsOn(i) ? now >= range.max - 0.5f : now <= range.min + 0.5f;
        if (disabled == button->hasAttribute("disabled")) continue;
        changed = true;
        if (disabled) button->setAttribute("disabled", "");
        else button->removeAttribute("disabled");
    }
    return changed;
}

bool settleMarkers(Document& doc, const Element* scroller, Controls& c) {
    if (c.markers.empty() || (c.pinned && hasCurrent(c))) return false;
    std::vector<Element*> items;
    for (const Marker& m : c.markers) items.push_back(m.item.get());
    const int at = currentOf(doc, scroller, items);
    if (at < 0 || items[static_cast<size_t>(at)] == c.current.get()) return false;
    c.current.assign(&doc, items[static_cast<size_t>(at)]);
    return true;
}

bool settle(Document& doc, Element* scroller, Controls& c) {
    const bool buttons = settleButtons(scroller, c), markers = settleMarkers(doc, scroller, c);
    if (buttons || markers) scroller->markInlineStyleDirty();
    return buttons || markers;
}

// --- links ----------------------------------------------------------------

const Element* scrollerOf(const Element* target) {
    for (const Element* p = target->layoutParent(); p; p = p->layoutParent()) {
        if (isViewportElement(p)) return nullptr;
        if (isScroller(p)) return p;
    }
    return nullptr;
}

void collectLinks(Document& doc, Element* parent, std::vector<LinkGroup::Link>& out) {
    for (Node* n : parent->childNodes()) {
        if (n->nodeType() != NodeType::Element) continue;
        auto* el = static_cast<Element*>(n);
        const std::string& href = el->tagName() == "A" ? el->getAttribute("href") : std::string();
        if (href.size() > 1 && href[0] == '#')
            if (Element* target = doc.getElementById(href.substr(1)))
                out.push_back({ElementHandle(&doc, el), ElementHandle(&doc, target)});
        collectLinks(doc, el, out);
    }
}

// Its first target's scroller is the group's: links to what is in another
// one are never current.
bool settleLinks(Document& doc, LinkGroup& g, const Element* scrolled, bool any) {
    const Element* scroller = nullptr;
    bool known = false;
    std::vector<Element*> targets;
    for (const LinkGroup::Link& l : g.links) {
        Element* target = l.link.get() ? l.target.get() : nullptr;
        if (target) {
            const Element* its = scrollerOf(target);
            if (!known) scroller = its;
            known = true;
            if (its != scroller) target = nullptr;
        }
        targets.push_back(target);
    }
    if (!known || (!any && scroller != scrolled)) return false;
    const int at = currentOf(doc, scroller, targets);
    Element* link = at < 0 ? nullptr : g.links[static_cast<size_t>(at)].link.get();
    if (link == g.current.get()) return false;
    g.current.assign(&doc, link);
    // The ones between the two are before or after it otherwise now.
    for (const LinkGroup::Link& l : g.links)
        if (Element* el = l.link.get()) el->markPaintDirty();
    return true;
}

}  // namespace

void insertScrollControls(std::vector<Node*>& nodes) {
    if (!scrollControlsInUse()) return;
    std::vector<Node*> out;
    bool any = false;
    for (size_t i = 0; i < nodes.size(); ++i) {
        const Controls* c = nodes[i]->nodeType() == NodeType::Element ? controlsOf(static_cast<Element*>(nodes[i])) : nullptr;
        if (c && !any) {
            any = true;
            out.assign(nodes.begin(), nodes.begin() + static_cast<std::ptrdiff_t>(i));
        }
        if (c && c->group && c->groupFirst) out.push_back(c->group);
        if (any) out.push_back(nodes[i]);
        if (!c) continue;
        for (Element* button : c->buttons)
            if (button) out.push_back(button);
        if (c->group && !c->groupFirst) out.push_back(c->group);
    }
    if (any) nodes = std::move(out);
}

Element* scrollControlOf(const Element* el, std::string_view pseudo) {
    if (!el || !scrollControlsInUse() || !pseudo.starts_with("scroll-")) return nullptr;
    if (pseudo == "scroll-marker") {
        for (const Element* p = el->parentElement(); p; p = p->parentElement()) {
            const Controls* c = controlsOf(p);
            if (!c || !c->group) continue;
            for (const Marker& m : c->markers)
                if (m.item.get() == el) return m.box;
            return nullptr;
        }
        return nullptr;
    }
    const Controls* c = controlsOf(el);
    if (!c) return nullptr;
    if (pseudo == "scroll-marker-group") return c->group;
    if (!pseudo.starts_with("scroll-button(") || !pseudo.ends_with(")")) return nullptr;
    const std::string_view side = pseudo.substr(14, pseudo.size() - 15);
    for (int i = 0; i < 4; ++i)
        if (side == kSides[i]) return c->buttons[i];
    const bool vertical = side == "up" || side == "down" || side == "prev" || side == "next";
    const bool on = side == "down" || side == "right" || side == "next";
    if (!on && side != "up" && side != "left" && side != "prev") return nullptr;
    for (int i = 0; i < 4; ++i)
        if (scrollsVertically(el, i) == vertical && scrollsOn(i) == on) return c->buttons[i];
    return nullptr;
}

Element* scrollControlOwner(const Node* node) {
    const Element* marker = nullptr;
    for (const Node* n = node; n; n = n->parentNode()) {
        if (n->nodeType() == NodeType::Element) {
            const auto* el = static_cast<const Element*>(n);
            if (el->tagName() == "::SCROLL-MARKER") marker = el;
            continue;
        }
        const auto* root = dynamic_cast<const ShadowRoot*>(n);
        if (!root || !root->options().beside) return nullptr;
        if (const Controls* c = marker ? controlsOf(root->host()) : nullptr)
            for (const Marker& m : c->markers)
                if (m.box == marker)
                    if (Element* item = m.item.get()) return item;
        return root->host();
    }
    return nullptr;
}

void updateScrollControls(Document& doc, const std::vector<Element*>& restyled) {
    const Cascade& cascade = doc.cascade();
    const bool buttons = cascade.hasPseudoElementRules("scroll-button");
    const bool markers = cascade.hasPseudoElementRules("scroll-marker") || cascade.hasPseudoElementRules("scroll-marker-group");
    const bool links = cascade.usesScrollTargets();
    if (!buttons && !markers && !links && !allOf(&doc)) return;

    All& all = ensureAll(doc);
    doc.muteMutations(true);   // no page's observer is told of the boxes
    // The scrollers to look at again: what was restyled, and what it is in.
    std::vector<Element*> again;
    std::unordered_set<const Element*> seen;
    for (Element* el : restyled) {
        if (all.scrollers.count(el) || buttons) again.push_back(el);
        for (Element* p = el; p && seen.insert(p).second; p = p->parentElement()) {
            if (markers && !groupSide(p).empty()) again.push_back(p);
            if (links && valueOf(p->computedStyle(), "scroll-target-group") == "auto") all.groups.try_emplace(p);
        }
    }
    std::unordered_set<const Element*> done;
    for (Element* el : again)
        if (done.insert(el).second) remake(doc, el);

    std::vector<Element*> scrollers;
    for (const auto& [el, c] : all.scrollers) scrollers.push_back(c->root->host());
    for (Element* el : scrollers) styleControls(doc, el, *all.scrollers.find(el)->second);

    for (auto it = all.groups.begin(); it != all.groups.end();) {
        auto* group = const_cast<Element*>(it->first);
        if (!links || valueOf(group->computedStyle(), "scroll-target-group") != "auto") {
            it = all.groups.erase(it);
            continue;
        }
        it->second.links.clear();
        collectLinks(doc, group, it->second.links);
        ++it;
    }
    doc.muteMutations(false);
}

bool settleScrollControls(Document& doc) {
    All* all = allOf(&doc);
    if (!all) return false;
    bool changed = false;
    for (const auto& [el, c] : all->scrollers) changed = settle(doc, c->root->host(), *c) || changed;
    for (auto& [el, group] : all->groups) changed = settleLinks(doc, group, nullptr, /*any=*/true) || changed;
    return changed;
}

void noteScrollControls(Document& doc, const Element* scroller) {
    All* all = allOf(&doc);
    if (!all) return;
    if (scroller) {
        const auto it = all->scrollers.find(scroller);
        if (it != all->scrollers.end()) {
            Controls& c = *it->second;
            if (c.pinned) {
                const float left = std::hypot(scroller->scrollLeftValue() - c.toX, scroller->scrollTopValue() - c.toY);
                if (left < 1) c.arrived = true;
                else if (c.arrived || left > c.left + 1) c.pinned = false;
                c.left = left;
            }
            settle(doc, c.root->host(), c);
        }
    }
    for (auto& [el, group] : all->groups) settleLinks(doc, group, scroller, /*any=*/false);
}

void forgetScrollControls(Document& doc, const Element* scroller) {
    All* all = allOf(&doc);
    if (!all) return;
    all->groups.erase(scroller);
    const auto it = all->scrollers.find(scroller);
    if (it == all->scrollers.end()) return;
    const std::unique_ptr<Controls> c = std::move(it->second);
    all->scrollers.erase(it);
    c->root->setHost(nullptr);
    doc.freeNode(c->root);
}

void activateScrollControl(Element* box) {
    const ShadowRoot* root = box ? box->containingShadowRoot() : nullptr;
    Element* scroller = root && root->options().beside ? root->host() : nullptr;
    Controls* c = controlsOf(scroller);
    if (!c || box->hasAttribute("disabled")) return;
    const ScrollRange rangeX = scrollRangeOf(scroller, true), rangeY = scrollRangeOf(scroller, false);
    float x = clampedScrollLeftOf(scroller), y = clampedScrollTopOf(scroller);
    const AbsoluteRect view = absoluteContentBox(scroller);
    bool known = false;
    for (int i = 0; i < 4; ++i) {
        if (c->buttons[i] != box) continue;
        known = true;
        const float way = scrollsOn(i) ? kPage : -kPage;
        if (scrollsVertically(scroller, i)) y += way * view.height;
        else x += way * view.width;
    }
    Document& doc = *scroller->document();
    for (const Marker& m : c->markers) {
        Element* item = m.box == box ? m.item.get() : nullptr;
        if (!item) continue;
        known = true;
        const AbsolutePoint to = startOf(item, scroller, view);
        c->current.assign(&doc, item);
        c->pinned = true;
        c->arrived = false;
        c->toX = rangeX.clamp(to.x);
        c->toY = rangeY.clamp(to.y);
        c->left = std::hypot(c->toX - x, c->toY - y);
        if (c->left < 1) c->arrived = true;
        x = to.x;
        y = to.y;
        scroller->markInlineStyleDirty();
        break;
    }
    if (!known) return;
    x = rangeX.clamp(x);
    y = rangeY.clamp(y);
    if (valueOf(scroller->computedStyle(), "scroll-behavior") == "smooth" && doc.scrollMotion()) {
        doc.scrollMotion()->start(scroller, x, y);
        return;
    }
    // (Its listeners may do away with it.)
    const ElementHandle held(&doc, scroller);
    if (x != scroller->scrollLeftValue()) setElementScrollLeft(scroller, x);
    if (Element* still = held.get(); still && y != still->scrollTopValue()) setElementScrollTop(still, y);
}

Element* neighbourScrollMarker(const Element* box, bool on) {
    const ShadowRoot* root = isScrollControl(box) ? box->containingShadowRoot() : nullptr;
    const Controls* c = root ? controlsOf(root->host()) : nullptr;
    if (!c) return nullptr;
    const size_t n = c->markers.size();
    for (size_t i = 0; i < n; ++i)
        if (c->markers[i].box == box) return n > 1 ? c->markers[(i + (on ? 1 : n - 1)) % n].box : nullptr;
    return nullptr;
}

bool inScrollTargetState(const Element* el, std::string_view state) {
    const All* all = el ? allOf(el->document()) : nullptr;
    if (!all || !state.starts_with("target-")) return false;
    const auto holds = [&](int at, int current) {
        if (at < 0 || current < 0) return false;
        if (state == "target-current") return at == current;
        if (state == "target-before") return at < current;
        return state == "target-after" && at > current;
    };
    int at = -1, current = -1;
    if (isScrollControl(el)) {
        const ShadowRoot* root = el->containingShadowRoot();
        const Controls* c = root ? controlsOf(root->host()) : nullptr;
        if (!c) return false;
        const Element* item = c->current.get();
        for (size_t i = 0; i < c->markers.size(); ++i) {
            if (c->markers[i].box == el) at = static_cast<int>(i);
            if (item && c->markers[i].item.get() == item) current = static_cast<int>(i);
        }
        return holds(at, current);
    }
    for (const auto& [group, g] : all->groups) {
        at = current = -1;
        const Element* link = g.current.get();
        for (size_t i = 0; i < g.links.size(); ++i) {
            const Element* its = g.links[i].link.get();
            if (its == el) at = static_cast<int>(i);
            if (link && its == link) current = static_cast<int>(i);
        }
        if (holds(at, current)) return true;
    }
    return false;
}

}  // namespace bro::dom
