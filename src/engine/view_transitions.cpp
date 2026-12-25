#include "engine/view_transitions.h"

#include "engine/engine_impl.h"
#include "engine/inspector_highlight.h"

#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/view_transition.h"
#include "dom/web_animations.h"
#include "layout/element_ref_adapter.h"
#include "render/command_buffer.h"
#include "render/recording_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <unordered_map>
#include <utility>

namespace bro::engine {

namespace {

using Style = htmlayout::css::ComputedStyle;

constexpr const char* kGroupKeyframes = "-ua-view-transition-group";
constexpr double kUpdateTimeoutMs = 4000.0;

const std::string& valueOf(const Style& s, std::string_view prop) {
    static const std::string none;
    const auto it = s.find(prop);
    return it == s.end() ? none : it->second;
}

std::string valueOr(const Style& s, std::string_view prop, const char* otherwise) {
    const std::string& v = valueOf(s, prop);
    return v.empty() ? std::string(otherwise) : v;
}

std::string number(float v) {
    char text[48];
    std::snprintf(text, sizeof(text), "%.4f", v == 0.0f ? 0.0 : static_cast<double>(v));
    return text;
}

std::string px(float v) { return number(v) + "px"; }

// The transform of a `w` x `h` box that `m` places from its corner, about its
// centre (transform-origin's initial value).
std::string matrixText(const float (&m)[6], float w, float h) {
    const float ox = w / 2, oy = h / 2;
    return "matrix(" + number(m[0]) + ", " + number(m[1]) + ", " + number(m[2]) + ", " + number(m[3]) + ", " +
           number(m[4] + m[0] * ox + m[2] * oy - ox) + ", " + number(m[5] + m[1] * ox + m[3] * oy - oy) + ")";
}

using Taking = std::unordered_map<const dom::Element*, std::string>;

// The captured elements that have a name, and it.
Taking takingPart(const std::vector<layout::DrawTraversal::CapturedPicture>& pictures, const std::vector<std::string>& names) {
    Taking out;
    for (size_t i = 0; i < pictures.size(); ++i)
        if (!names[i].empty()) out.emplace(pictures[i].element, names[i]);
    return out;
}

const layout::TransitionBox* boxOf(const layout::TransitionBox& in, dom::PseudoId pseudo) {
    if (in.pseudo == pseudo) return &in;
    for (const layout::TransitionBox& c : in.children)
        if (const layout::TransitionBox* found = boxOf(c, pseudo)) return found;
    return nullptr;
}

}  // namespace

// ---------------------------------------------------------------------------
// Recording
// ---------------------------------------------------------------------------

// The app document's traversal, set up to record the page whole: nothing a
// layer of its own, what the compositor would place (a canvas, a scene, an
// iframe) drawn in as a picture. Put back as every pass leaves it.
struct ViewTransitions::Walk {
    Walk(ViewTransitions& vt, dom::Document& doc) : im(vt.engine_.impl()), before(im.recordingRenderer_->buffer()) {
        using PaintMode = layout::DrawTraversal::PaintMode;
        layout::DrawTraversal& t = *im.drawTraversal_;
        t.setPaintMode(PaintMode::All);
        t.setPromotedElements(nullptr);
        t.setScrollLayerHost(nullptr);
        t.setTerminalLayers(false);
        t.setShellClientWindowsLayer(false);
        t.setClientWindows(nullptr, nullptr, 0);
        t.setSnapScale(im.deviceScale_.render);
        t.setBasePath(doc.basePath());
        t.setLayerBreakCallback([&vt, this](const layout::DrawTraversal::LayerBreak& lb) {
            if (lb.localW <= 0 || lb.localH <= 0) return;
            if (const gfx::ImageRef img = vt.stillOf(lb))
                im.recordingRenderer_->drawPicture(img, 0, 0, static_cast<float>(img->width()),
                                                   static_cast<float>(img->height()), lb.localX, lb.localY, lb.localW,
                                                   lb.localH);
        });
    }
    ~Walk() {
        im.drawTraversal_->setLayerBreakCallback(nullptr);
        im.drawTraversal_->setSnapScale(0.0f);
        im.recordingRenderer_->setBuffer(before);
    }
    Walk(const Walk&) = delete;
    Walk& operator=(const Walk&) = delete;

    void into(render::CommandBuffer* buffer) { im.recordingRenderer_->setBuffer(buffer); }

    Engine::Impl& im;
    render::CommandBuffer* before;
};

std::vector<layout::DrawTraversal::CapturedPicture> ViewTransitions::recordPictures(
    dom::Element* root, int w, int h, float scrollY, const std::unordered_set<dom::Element*>& captured) {
    std::vector<layout::DrawTraversal::CapturedPicture> pictures;
    Engine::Impl& im = engine_.impl();
    Walk walk(*this, *doc_);
    render::CommandBuffer stray;  // (were there no picture to draw them into)
    walk.into(&stray);
    render::RecordingRenderer* recorder = im.recordingRenderer_.get();
    im.drawWithElementScrollbars(*im.drawTraversal_, recorder, root, 0.0f, -scrollY, im.deviceScale_.render, nullptr,
                                 recorder, [&] {
                                     pictures = im.drawTraversal_->drawCaptured(root, 0.0f, -scrollY, w, h, captured);
                                     // The bars it did not come to go on the page's own.
                                     if (!pictures.empty()) walk.into(pictures.front().commands.get());
                                 });
    im.drawSelectionHighlight(recorder, -scrollY);
    if (dom::Element* el = im.inspector_->outlined()) drawInspectorHighlight(recorder, el, scrollY, 0, 0, w, h);
    return pictures;
}

// The elements under `root` with a name that a picture can be made of. (One
// that is not rendered gets none; the walk does not come to it.)
std::unordered_set<dom::Element*> ViewTransitions::named(dom::Element* root) const {
    std::unordered_set<dom::Element*> out;
    std::vector<dom::Element*> todo{root};
    while (!todo.empty()) {
        dom::Element* el = todo.back();
        todo.pop_back();
        const std::string& display = valueOf(el->computedStyle(), "display");
        if (display == "none") continue;
        if (el != root && display != "contents" && !dom::viewTransitionNameOf(el).empty()) out.insert(el);
        if (el->tagName() == "svg") continue;  // painted as one
        for (dom::Element* child : el->children()) todo.push_back(child);
    }
    return out;
}

ViewTransitions::Placement ViewTransitions::placementOf(dom::Element* root, dom::Element* el, float w, float h,
                                                        float scrollY) {
    Placement p;
    if (el == root) {
        p.w = w;
        p.h = h;
        return p;
    }
    const auto& box = el->layoutBox();
    p.w = box.fullWidth();
    p.h = box.fullHeight();
    const dom::AbsoluteFrame frame = dom::computeAbsoluteFrame(el);
    const float x = frame.ox - box.padding.left - box.border.left;
    const float y = frame.oy - box.padding.top - box.border.top;
    // Its transform and its ancestors', as the affine map three corners give.
    float a = 1, b = 0, c = 0, d = 1, tx = x, ty = y;
    if (frame.hasTransform) {
        frame.transform.project2D(x, y, 0.0f, tx, ty);
        float px1 = 0, py1 = 0;
        if (p.w > 0) {
            frame.transform.project2D(x + p.w, y, 0.0f, px1, py1);
            a = (px1 - tx) / p.w;
            b = (py1 - ty) / p.w;
        }
        if (p.h > 0) {
            frame.transform.project2D(x, y + p.h, 0.0f, px1, py1);
            c = (px1 - tx) / p.h;
            d = (py1 - ty) / p.h;
        }
    }
    ty -= scrollY;
    const float m[6] = {a, b, c, d, tx, ty};
    std::copy(std::begin(m), std::end(m), p.m);
    p.transform = matrixText(p.m, p.w, p.h);
    return p;
}

ViewTransitions::Placement ViewTransitions::within(const Placement& p, const Placement& outer) {
    const float* o = outer.m;
    const float det = o[0] * o[3] - o[1] * o[2];
    if (std::fabs(det) < 1e-12f) return p;
    const auto linear = [&](float x, float y, float& ox, float& oy) {
        ox = (o[3] * x - o[2] * y) / det;
        oy = (o[0] * y - o[1] * x) / det;
    };
    Placement in = p;
    linear(p.m[0], p.m[1], in.m[0], in.m[1]);
    linear(p.m[2], p.m[3], in.m[2], in.m[3]);
    linear(p.m[4] - o[4], p.m[5] - o[5], in.m[4], in.m[5]);
    in.transform = matrixText(in.m, in.w, in.h);
    return in;
}

void ViewTransitions::readOwn(Group& group, const dom::Element* el) {
    group.blend = valueOr(el->computedStyle(), "mix-blend-mode", "normal");
    group.backdrop = valueOr(el->computedStyle(), "backdrop-filter", "none");
    group.classes.clear();
    for (const std::string& c : dom::viewTransitionClassesOf(el)) group.classes += ' ' + c;
}

bool ViewTransitions::namesOf(const std::vector<layout::DrawTraversal::CapturedPicture>& pictures,
                              std::vector<std::string>& names) {
    names.clear();
    std::unordered_set<std::string> seen;
    for (const auto& p : pictures) {
        names.push_back(dom::viewTransitionNameOf(p.element));
        if (names.back().empty() || seen.insert(names.back()).second) continue;
        skip(id_, "InvalidStateError", "two elements have the view-transition-name '" + names.back() + "'");
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// The course of a transition
// ---------------------------------------------------------------------------

void ViewTransitions::start(uint64_t id, std::vector<std::string> types) {
    skipCurrent("AbortError", "another view transition started");
    Engine::Impl& im = engine_.impl();
    id_ = id;
    doc_ = engine_.document();
    root_.assign(doc_, doc_ ? doc_->documentElement() : nullptr);
    phase_ = Phase::Capture;
    if (doc_) dom::setActiveViewTransition(doc_, std::move(types));

    if (!root() || !im.recordingRenderer_ || !im.drawTraversal_)
        return skip(id, "InvalidStateError", "there is no page to capture");
    if (!im.pageVisible_) return skip(id, "InvalidStateError", "the page is hidden");
    // Its client windows are the compositor's, between the page's own layers.
    if (engine_.isShellApp() && im.drmCtx_ && im.drmCtx_->compositor)
        return skip(id, "InvalidStateError", "a shell with client windows has no view transitions");
    im.uiDirty_ = true;
}

void ViewTransitions::skip(uint64_t id, const char* error, const std::string& message) {
    if (!active() || id != id_) return;
    const bool called = phase_ != Phase::Capture;
    end();
    if (!called && client_.callUpdate) client_.callUpdate(id);
    if (client_.skipped) client_.skipped(id, error, message);
}

void ViewTransitions::setTypes(uint64_t id, std::vector<std::string> types) {
    if (active() && id == id_ && doc_) dom::setActiveViewTransition(doc_, std::move(types));
}

void ViewTransitions::capture() {
    dom::Element* r = root();
    Engine::Impl& im = engine_.impl();
    engine_.flushLayoutForRead(doc_);
    im.updateSelectionSnapshot();
    const int w = engine_.contentWidth(), h = engine_.contentHeight();
    const float scrollY = im.scrollY_;

    const auto pictures = recordPictures(r, w, h, scrollY, named(r));
    std::vector<std::string> names;
    if (!namesOf(pictures, names)) return;

    auto whole = std::make_shared<render::CommandBuffer>();
    {
        Walk walk(*this, *doc_);
        walk.into(whole.get());
        render::RecordingRenderer* recorder = im.recordingRenderer_.get();
        im.drawWithElementScrollbars(*im.drawTraversal_, recorder, r, 0.0f, -scrollY, im.deviceScale_.render, nullptr,
                                     recorder, [&] { im.drawTraversal_->draw(r, 0.0f, -scrollY, w, h, 0); });
        im.drawSelectionHighlight(recorder, -scrollY);
    }
    held_ = std::move(whole);

    const Taking taking = takingPart(pictures, names);
    for (size_t i = 0; i < pictures.size(); ++i) {
        if (names[i].empty()) continue;
        const auto& p = pictures[i];
        Group g;
        g.outer = dom::viewTransitionOuterOf(p.element, taking);
        g.name = names[i];
        g.hasOld = true;
        g.before = {p.commands, p.x, p.y, p.w, p.h};
        g.from = placementOf(r, p.element, static_cast<float>(w), static_cast<float>(h), scrollY);
        readOwn(g, p.element);
        groups_.push_back(std::move(g));
    }

    w_ = w;
    h_ = h;
    heldSince_ = im.clock_.now();
    phase_ = Phase::Updating;
    im.markAppBaseDirty();
    if (client_.callUpdate) client_.callUpdate(id_);
}

void ViewTransitions::updateDone(uint64_t id, bool ok) {
    if (phase_ != Phase::Updating || id != id_) return;
    if (ok) activate();
    else end();
}

void ViewTransitions::activate() {
    dom::Element* r = root();
    if (!r || r != doc_->documentElement())
        return skip(id_, "InvalidStateError", "the document element was replaced");
    Engine::Impl& im = engine_.impl();
    engine_.flushLayoutForRead(doc_);
    im.updateSelectionSnapshot();
    const int w = engine_.contentWidth(), h = engine_.contentHeight();
    if (w != w_ || h != h_) return skip(id_, "InvalidStateError", "the viewport changed size");
    const float scrollY = im.scrollY_;

    const auto pictures = recordPictures(r, w, h, scrollY, named(r));
    std::vector<std::string> names;
    if (!namesOf(pictures, names)) return;
    const Taking taking = takingPart(pictures, names);
    for (size_t i = 0; i < pictures.size(); ++i) {
        if (names[i].empty()) continue;
        auto g = std::find_if(groups_.begin(), groups_.end(), [&](const Group& o) { return o.name == names[i]; });
        if (g == groups_.end()) {
            groups_.emplace_back();
            g = std::prev(groups_.end());
            g->name = names[i];
        }
        g->hasNew = true;
        g->outer = dom::viewTransitionOuterOf(pictures[i].element, taking);
        g->live.assign(doc_, pictures[i].element);
        readOwn(*g, pictures[i].element);
    }
    for (Group& g : groups_) {
        g.group = dom::viewTransitionPseudo("view-transition-group", g.name);
        g.pair = dom::viewTransitionPseudo("view-transition-image-pair", g.name);
        g.inner = dom::viewTransitionPseudo("view-transition-group-children", g.name);
        g.oldId = dom::viewTransitionPseudo("view-transition-old", g.name);
        g.newId = dom::viewTransitionPseudo("view-transition-new", g.name);
    }
    pageInGroup_ = !names.empty() && !names.front().empty();
    adopt(pictures, w, h, scrollY);

    held_.reset();
    phase_ = Phase::Animating;
    im.animationManager_.setKeyframes(&doc_->cascade().keyframes());
    resolveTree();
    im.markAppBaseDirty();
    if (client_.ready) client_.ready(id_);
}

void ViewTransitions::adopt(const std::vector<layout::DrawTraversal::CapturedPicture>& pictures, int w, int h,
                            float scrollY) {
    dom::Element* r = root();
    for (Group& g : groups_) {
        if (!g.hasNew) continue;
        dom::Element* el = g.live.get();
        const auto p = std::find_if(pictures.begin(), pictures.end(), [el](const auto& o) { return el && o.element == el; });
        if (p == pictures.end()) {
            lost_ = true;  // it goes on as it last was until the next frame ends this
            continue;
        }
        g.now = {p->commands, p->x, p->y, p->w, p->h};
        g.to = placementOf(r, el, static_cast<float>(w), static_cast<float>(h), scrollY);
    }
    page_ = {};
    if (!pageInGroup_ && !pictures.empty()) {
        const auto& p = pictures.front();
        page_ = {p.commands, p.x, p.y, p.w, p.h};
    }

    Engine::Impl& im = engine_.impl();
    const SelectionSnapshot& sel = im.input_.selectionSnapshot;
    live_.w = w;
    live_.h = h;
    live_.scrollY = scrollY;
    live_.epoch = dom::Element::paintEpoch();
    // (The selection and the inspector's highlight are drawn over it unstamped.)
    live_.reusable = !pictures.empty() && std::all_of(pictures.begin(), pictures.end(), [](const auto& p) { return p.still; }) &&
                     sel.rects.empty() && !sel.hasCaret && sel.compUnderlines.empty() && !im.inspector_->visible() &&
                     !im.inspector_->outlined();
}

void ViewTransitions::refresh(int w, int h, float scrollY) {
    dom::Element* r = root();
    const SelectionSnapshot& sel = engine_.impl().input_.selectionSnapshot;
    if (live_.reusable && live_.w == w && live_.h == h && live_.scrollY == scrollY && r->paintStamp() < live_.epoch &&
        sel.rects.empty() && !sel.hasCaret && sel.compUnderlines.empty() && !engine_.impl().inspector_->visible() &&
        !engine_.impl().inspector_->outlined())
        return;
    std::unordered_set<dom::Element*> captured;
    for (const Group& g : groups_)
        if (dom::Element* el = g.live.get(); el && el != r) captured.insert(el);
    adopt(recordPictures(r, w, h, scrollY, captured), w, h, scrollY);
}

void ViewTransitions::frame() {
    if (!active()) return;
    Engine::Impl& im = engine_.impl();
    const uint64_t id = id_;
    dom::Element* r = root();
    if (!r || r != doc_->documentElement()) return skip(id, "InvalidStateError", "the document element was replaced");
    if (phase_ == Phase::Capture) return capture();
    if (engine_.contentWidth() != w_ || engine_.contentHeight() != h_)
        return skip(id, "InvalidStateError", "the viewport changed size");

    const double now = im.clock_.now();
    if (phase_ == Phase::Updating) {
        if (now - heldSince_ > kUpdateTimeoutMs)
            skip(id, "TimeoutError", "the update callback took more than 4 seconds");
        return;
    }

    // The layout pass ticks these when it runs; what moves here does not make
    // the document dirty, so it need not.
    im.animationManager_.setKeyframes(&doc_->cascade().keyframes());
    im.transitionManager_.tick(now);
    im.animationManager_.tick(now);
    im.webAnimationManager_.tick(now);
    for (dom::Element* el : im.webAnimationManager_.finishedThisTick()) el->markDirty();
    im.dispatchPendingCssEvents();
    if (phase_ != Phase::Animating || id_ != id) return;  // a listener ended it
    if (lost_) return skip(id, "InvalidStateError", "an element of the transition is no longer rendered");

    im.markAppBaseDirty();
    if (finishing_ || holding_ || moving()) return;
    if (!client_.callFinish) return finish(id);
    finishing_ = true;
    client_.callFinish(id);
}

bool ViewTransitions::moving() const {
    const dom::WebAnimationManager& web = engine_.impl().webAnimationManager_;
    const auto all = web.viewTransitionAnimations(root());
    return std::any_of(all.begin(), all.end(), [&](uint64_t a) {
        const dom::WebAnimation* rec = web.find(a);
        return rec && (rec->state == dom::WebAnimState::Running || rec->state == dom::WebAnimState::Paused);
    });
}

void ViewTransitions::finish(uint64_t id) {
    if (phase_ != Phase::Animating || id != id_) return;
    finishing_ = false;
    if (holding_ || moving()) return;
    end();
    if (client_.finished) client_.finished(id);
}

void ViewTransitions::end() {
    Engine::Impl& im = engine_.impl();
    if (dom::Element* r = root()) {
        const double now = im.clock_.now();
        const auto dropOne = [&](dom::PseudoId p) {
            im.transitionManager_.dropPseudo(r, p, now);
            im.animationManager_.dropPseudo(r, p, now);
        };
        if (phase_ == Phase::Animating) {
            dropOne(dom::viewTransitionPseudo("view-transition", {}));
            for (const Group& g : groups_)
                for (const dom::PseudoId p : {g.group, g.pair, g.inner, g.oldId, g.newId}) dropOne(p);
        }
        im.webAnimationManager_.dropViewTransition(r);
    }
    if (doc_) {
        dom::clearActiveViewTransition(doc_);
        doc_->markPaintDirty();
    }
    drop();
    im.markAppBaseDirty();
}

void ViewTransitions::drop() {
    if (doc_) dom::forgetActiveViewTransition(doc_);
    phase_ = Phase::None;
    id_ = 0;
    doc_ = nullptr;
    root_.reset();
    held_.reset();
    groups_.clear();
    lost_ = false;
    holding_ = false;
    finishing_ = false;
    page_ = {};
    pageInGroup_ = false;
    live_ = {};
    tree_ = {};
    transitioning_.clear();
}

// ---------------------------------------------------------------------------
// The pseudo-elements
// ---------------------------------------------------------------------------

// `name` as Cascade::resolvePseudo takes it. `parent` is the style of the
// pseudo-element it is in, `vars` what the UA sheet's rules ask for it
// (default_styles.h), as custom properties it inherits. `from`: a group's old
// placement, which its own animation starts at.
Style ViewTransitions::resolve(const std::string& name, dom::PseudoId pseudo, const Style& parent, const Vars& vars,
                               const Placement* from) {
    dom::Element* r = root();
    Engine::Impl& im = engine_.impl();
    const double now = im.clock_.now();

    // (Not a plain copy, which would bring the set its children inherit, made
    // before these were in it.)
    Style over(static_cast<const htmlayout::css::StyleMap&>(parent));
    over.inheritedVars = parent.inheritedVars;
    for (const auto& [var, value] : vars) over[var] = value;

    Style style = doc_->cascade().resolvePseudo(*layout::ElementRefAdapter::getOrCreate(r), name, over);
    doc_->resolveColorSchemeValues(style);

    const auto last = transitioning_.find(pseudo);
    if (last != transitioning_.end()) im.transitionManager_.onStyleChange(r, last->second, style, now, pseudo);
    im.animationManager_.onStyleChange(r, style, now, pseudo);
    if (from) setGroupStart(pseudo, *from);
    im.webAnimationManager_.applyOverrides(r, style, now, pseudo);

    if (valueOf(style, "transition-duration").find_first_of("123456789") != std::string::npos)
        transitioning_.insert_or_assign(pseudo, style);
    else if (last != transitioning_.end())
        transitioning_.erase(last);
    return style;
}

// The UA keyframes name no place, being every group's: this one's is put in
// them. (A keyframe script has set is not theirs.)
void ViewTransitions::setGroupStart(dom::PseudoId group, const Placement& from) {
    dom::WebAnimationManager& web = engine_.impl().webAnimationManager_;
    for (const uint64_t id : web.viewTransitionAnimations(root())) {
        dom::WebAnimation* a = web.find(id);
        if (!a || a->pseudo != group || a->cssName != kGroupKeyframes) continue;
        for (dom::WebAnimKeyframe& kf : a->keyframes) {
            if (kf.offset != 0.0f) continue;
            for (auto& [prop, value] : kf.props) {
                if (value != "0" && value != "0px" && value != "none") continue;
                if (prop == "transform") value = from.transform;
                else if (prop == "width") value = px(from.w);
                else if (prop == "height") value = px(from.h);
            }
        }
    }
}

void ViewTransitions::resolveTree() {
    const auto timing = [](const Style& s) {
        return Vars{{"--ua-vt-duration", valueOr(s, "animation-duration", "0s")},
                    {"--ua-vt-delay", valueOr(s, "animation-delay", "0s")},
                    {"--ua-vt-timing", valueOr(s, "animation-timing-function", "ease")},
                    {"--ua-vt-fill", valueOr(s, "animation-fill-mode", "none")}};
    };

    // The groups in each, and those in none (view-transition-group).
    std::unordered_map<const Group*, std::vector<const Group*>> inside;
    for (const Group& g : groups_) {
        const auto outer = std::find_if(groups_.begin(), groups_.end(), [&](const Group& o) { return o.name == g.outer; });
        inside[g.outer.empty() || outer == groups_.end() ? nullptr : &*outer].push_back(&g);
    }

    std::function<layout::TransitionBox(const Group&, const Group* in, const Style& parent, bool alone)> groupBox;
    // The groups of `in`, or of ::view-transition itself, into `box`.
    const std::function<void(layout::TransitionBox&, const Group*)> addGroups = [&](layout::TransitionBox& box, const Group* in) {
        const std::vector<const Group*>& those = inside[in];
        box.children.reserve(those.size());
        for (const Group* g : those) box.children.push_back(groupBox(*g, in, box.style, those.size() == 1));
    };

    const auto groupOf = [&](const Group& g, const Group* in, const Style& parent, bool alone) {
        const bool both = g.hasOld && g.hasNew;
        const std::string named = "(" + g.name + g.classes + ")";
        const auto nested = inside.find(&g);
        const bool holds = nested != inside.end() && !nested->second.empty();
        // As the group it is in sees it, that one's own ends beside its.
        Placement at = g.hasNew ? g.to : g.from, from = g.from;
        if (in) {
            at = within(at, in->hasNew ? in->to : in->from);
            from = within(from, in->hasOld ? in->from : in->to);
        }

        layout::TransitionBox group;
        group.pseudo = g.group;
        group.style = resolve("view-transition-group" + named + (alone ? ":only-child" : ""), g.group, parent,
                              {{"--ua-vt-width", px(at.w)},
                               {"--ua-vt-height", px(at.h)},
                               {"--ua-vt-transform", at.transform},
                               {"--ua-vt-animation", both ? kGroupKeyframes : "none"},
                               {"--ua-vt-blend", g.blend},
                               {"--ua-vt-backdrop", g.backdrop}},
                              both ? &from : nullptr);

        layout::TransitionBox pair;
        pair.pseudo = g.pair;
        Vars vars = timing(group.style);
        vars.emplace_back("--ua-vt-isolation", both ? "isolate" : "auto");
        pair.style = resolve("view-transition-image-pair" + named + (holds ? ":first-child" : ""), g.pair, group.style, vars);

        const auto image = [&](const char* part, dom::PseudoId pseudo, const char* animation, const Picture& p, bool page) {
            Vars own = timing(pair.style);
            own.emplace_back("--ua-vt-animation", animation);
            // Added together, the two of a picture that does not change are it.
            own.emplace_back("--ua-vt-blend", both ? "plus-lighter" : "normal");
            layout::TransitionBox box;
            box.pseudo = pseudo;
            box.style = resolve(part + named + (both ? "" : ":only-child"), pseudo, pair.style, own);
            box.picture = p.commands;
            box.picX = p.x;
            box.picY = p.y;
            box.picW = p.w;
            box.picH = p.h;
            box.picClipped = page;
            pair.children.push_back(std::move(box));
        };
        // (The page's own picture is as big as the viewport and at its corner.)
        const auto isPage = [&](const Picture& p) { return p.x == 0 && p.y == 0 && p.w == float(w_) && p.h == float(h_); };
        if (g.hasOld) image("view-transition-old", g.oldId, "-ua-view-transition-fade-out", g.before, isPage(g.before));
        if (g.hasNew) image("view-transition-new", g.newId, "-ua-view-transition-fade-in", g.now, isPage(g.now));

        group.children.push_back(std::move(pair));
        if (holds) {
            layout::TransitionBox children;
            children.pseudo = g.inner;
            children.style = resolve("view-transition-group-children" + named, g.inner, group.style, {});
            addGroups(children, &g);
            group.children.push_back(std::move(children));
        }
        return group;
    };
    groupBox = groupOf;

    layout::TransitionBox tree;
    tree.pseudo = dom::viewTransitionPseudo("view-transition", {});
    tree.style = resolve("view-transition", tree.pseudo, root()->computedStyle(), {});
    addGroups(tree, nullptr);
    tree_ = std::move(tree);
}

const Style* ViewTransitions::styleOf(dom::PseudoId pseudo) {
    if (phase_ != Phase::Animating || !root()) return nullptr;
    resolveTree();
    const layout::TransitionBox* box = pseudo == dom::PseudoId::None ? nullptr : boxOf(tree_, pseudo);
    return box ? &box->style : nullptr;
}

void ViewTransitions::record(int w, int h, float scrollY) {
    Engine::Impl& im = engine_.impl();
    render::RecordingRenderer* recorder = im.recordingRenderer_.get();
    if (phase_ == Phase::Updating) {
        recorder->recordSpan(held_);
        return;
    }
    dom::Element* r = root();
    if (phase_ != Phase::Animating || !r) return;
    refresh(w, h, scrollY);
    im.animationManager_.setKeyframes(&doc_->cascade().keyframes());
    resolveTree();
    if (page_.commands) recorder->recordSpan(page_.commands);
    im.drawTraversal_->paintTransitionTree(r, tree_, w, h);
}

ViewTransitions& Engine::viewTransitions() {
    if (!impl_->viewTransitions_) impl_->viewTransitions_ = std::make_unique<ViewTransitions>(*this);
    return *impl_->viewTransitions_;
}

ViewTransitions* Engine::existingViewTransitions() const { return impl_->viewTransitions_.get(); }

} // namespace bro::engine
