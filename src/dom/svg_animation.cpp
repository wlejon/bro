#include "dom/svg_animation_impl.h"

#include "dom/animated_class.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/shadow_root.h"

#include <algorithm>
#include <cctype>

namespace bro::dom {

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

bool sameNoCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}

// A time as the DOM gives it, a finite float.
double asFloat(double v) {
    constexpr double most = std::numeric_limits<float>::max();
    return static_cast<double>(static_cast<float>(std::clamp(v, -most, most)));
}

bool isSvgTag(const Element* el) { return sameNoCase(el->tagName(), "svg"); }

// The animated names that are properties of the style: laid over the computed
// style, where children inherit them.
bool isStyleName(std::string_view name) {
    static constexpr std::string_view kNames[] = {
        "fill", "fill-opacity", "fill-rule", "stroke", "stroke-opacity", "stroke-width", "stroke-linecap",
        "stroke-linejoin", "stroke-miterlimit", "stroke-dasharray", "stroke-dashoffset", "clip-rule", "clip-path",
        "paint-order", "color", "opacity", "stop-color", "stop-opacity", "flood-color", "flood-opacity",
        "lighting-color", "color-interpolation-filters", "font-family", "font-size", "font-weight", "font-style",
        "text-anchor", "dominant-baseline", "alignment-baseline", "baseline-shift", "letter-spacing", "word-spacing",
        "text-decoration", "marker-start", "marker-mid", "marker-end", "direction", "unicode-bidi", "display",
        "visibility", "overflow", "filter", "mask", "mask-type", "pointer-events", "cursor", "vector-effect",
        "mix-blend-mode", "transform-origin",
    };
    return std::find(std::begin(kNames), std::end(kNames), name) != std::end(kNames);
}

// Sizes the page's layout reads from the style, where SVG's own come from the
// attributes: an outermost <svg>'s and a <foreignObject>'s.
bool isLayoutSize(const Element* el, std::string_view name) {
    if (name != "width" && name != "height") return false;
    if (sameNoCase(el->tagName(), "foreignobject")) return true;
    const Element* parent = el->parentElement();
    return isSvgTag(el) && (!parent || parent->ns() != Element::Namespace::SVG);
}

bool isTransformName(std::string_view name) {
    return name == "transform" || name == "gradienttransform" || name == "patterntransform";
}

bool takesPx(std::string_view name) {
    return name == "font-size" || name == "width" || name == "height" || name == "letter-spacing" ||
           name == "word-spacing";
}

const std::string& attributeNoCase(const Element* el, const std::string& name) {
    const std::string& v = el->getAttribute(name);
    if (!v.empty()) return v;
    for (const auto& [key, value] : el->attributes())
        if (sameNoCase(key, name)) return value;
    return v;
}

// Tree order, for two elements of one tree.
bool before(const Element* a, const Element* b) {
    if (a == b) return false;
    std::vector<const Node*> up, down;
    for (const Node* n = a; n; n = n->parentNode()) up.push_back(n);
    for (const Node* n = b; n; n = n->parentNode()) down.push_back(n);
    size_t i = up.size(), j = down.size();
    while (i > 0 && j > 0 && up[i - 1] == down[j - 1]) { --i; --j; }
    if (i == 0 || j == 0) return i == 0 && j != 0;   // one holds the other
    if (i == up.size()) return a->nodeId() < b->nodeId();   // different trees
    const Node* parent = up[i];
    for (const Node* c : parent->childNodes()) {
        if (c == up[i - 1]) return true;
        if (c == down[j - 1]) return false;
    }
    return a->nodeId() < b->nodeId();
}

} // namespace

bool isSvgAnimationTag(std::string_view tag) {
    if (tag.size() != 3 && tag.size() != 7 && tag.size() != 13 && tag.size() != 16) return false;
    for (std::string_view t : {"animate", "set", "animatetransform", "animatemotion"})
        if (sameNoCase(tag, t)) return true;
    return false;
}

SvgAnimations::SvgAnimations(Document& doc) : doc_(doc) {}
SvgAnimations::~SvgAnimations() { animatedClassCount -= classes_; }

const std::string* SvgAnimations::classOf(const Element* el) const {
    const auto it = classes_ ? targets_.find(el) : targets_.end();
    if (it == targets_.end() || it->second.nodeId != el->nodeId()) return nullptr;
    for (const Value& v : it->second.values)
        if (v.name == "class") return &v.text;
    return nullptr;
}

const std::string* animatedClassOf(const Element* el) {
    const Document* doc = el->document();
    return doc && doc->svgAnimations() ? doc->svgAnimations()->classOf(el) : nullptr;
}

void SvgAnimations::note(Element* el) {
    if (find(el)) return;
    auto a = std::make_unique<Animation>();
    a->element = el;
    a->nodeId = el->nodeId();
    switch (el->tagName().size()) {
        case 3: a->tag = Tag::Set; break;
        case 7: a->tag = Tag::Animate; break;
        case 16: a->tag = Tag::Transform; break;
        default: a->tag = Tag::Motion; break;
    }
    index_[el] = a.get();
    list_.push_back(std::move(a));
}

Element* SvgAnimations::live(const Animation& a) const {
    return static_cast<Element*>(doc_.resolveNode(a.element, a.nodeId));
}

SvgAnimations::Animation* SvgAnimations::find(const Element* el) const {
    const auto it = index_.find(el);
    return it != index_.end() && it->second->nodeId == el->nodeId() ? it->second : nullptr;
}

Element* SvgAnimations::elementById(const std::string& id) const { return doc_.getElementById(id); }

const Element* SvgAnimations::timeRoot(const Element* el) {
    const Element* root = nullptr;
    for (const Element* p = el; p; p = p->parentElement())
        if (isSvgTag(p)) root = p;
    return root;
}

bool SvgAnimations::connected(const Element* el) const {
    for (const Node* n = el; n;) {
        if (n == doc_.documentElement()) return true;
        if (const Node* p = n->parentNode()) { n = p; continue; }
        const auto* shadow = dynamic_cast<const ShadowRoot*>(n);
        n = shadow ? shadow->host() : nullptr;
    }
    return false;
}

SvgAnimations::Container& SvgAnimations::containerOf(const Element* root, double now) {
    Container& c = containers_[root];
    if (c.nodeId != root->nodeId()) {
        c = Container{};
        c.nodeId = root->nodeId();
        c.start = now;
    }
    return c;
}

const SvgAnimations::Container* SvgAnimations::findContainer(const Element* svg) const {
    const Element* root = svg ? timeRoot(svg) : nullptr;
    if (!root) return nullptr;
    const auto it = containers_.find(root);
    return it != containers_.end() && it->second.nodeId == root->nodeId() ? &it->second : nullptr;
}

Element* SvgAnimations::targetOf(const Element* animation) const {
    for (const char* name : {"href", "xlink:href"}) {
        const std::string_view h = smilTrim(animation->getAttribute(name));
        if (h.empty()) continue;
        return h.size() > 1 && h[0] == '#' ? elementById(std::string(h.substr(1))) : nullptr;
    }
    return animation->parentElement();
}

void SvgAnimations::sample(double now) {
    const auto dead = [this](const auto& a) { return !live(*a); };
    if (std::any_of(list_.begin(), list_.end(), dead)) {
        // (Their address may be another element's by now: only their own entries go.)
        std::erase_if(index_, [&](const auto& e) { return !live(*e.second); });
        std::erase_if(list_, dead);
        std::erase_if(containers_, [this](const auto& c) { return !doc_.resolveNode(c.first, c.second.nodeId); });
    }
    animating_ = false;
    any_ = false;

    struct Run { Animation* a; Element* el; Container* time; };
    std::vector<Run> run;
    run.reserve(list_.size());
    for (const auto& a : list_) {
        Element* el = live(*a);
        const Element* root = connected(el) ? timeRoot(el) : nullptr;
        if (!root) continue;
        containerOf(root, now);
        // Its attributes (or an <mpath> in it) changed since they were read:
        // a change stamps it and what holds it.
        if (!a->version || el->paintStamp() >= a->readAt) parse(*a, el);
        run.push_back({a.get(), el, nullptr});
    }
    // (The containers are all made: the map moves no more.)
    for (Run& r : run) {
        r.time = &containers_[timeRoot(r.el)];
        const double t = r.time->time(now);
        for (const double at : r.a->pendingBegins) r.a->beginTimes.push_back(t + at);
        for (const double at : r.a->pendingEnds) r.a->endTimes.push_back(t + at);
        r.a->pendingBegins.clear();
        r.a->pendingEnds.clear();
    }
    any_ = !run.empty();

    // Until nothing moves: an interval may begin another animation's, whose
    // end begins the first's next (how loops are written).
    for (int round = 0; round < 4096; ++round) {
        bool moved = false;
        for (Run& r : run) moved |= advance(*r.a, r.time->time(now));
        if (!moved) break;
    }

    std::unordered_map<const Element*, Target> next;
    for (Run& r : run) {
        Animation& a = *r.a;
        if (a.quiet) {
            a.quiet = false;
            const bool active = a.hasCurrent && a.begun;
            const bool same = active && a.wasActive && a.current.begin == a.wasBegin;
            if (a.wasActive && !same) fire(a, "endEvent");
            if (active && !same) fire(a, "beginEvent");
        }
        const double t = r.time->time(now);
        r.time->sampled = t;

        if (!r.time->paused) {
            if (!a.hasCurrent) {
                // Nothing to come that is known.
            } else if (!a.begun || !a.constant() || std::isfinite(a.current.end)) {
                animating_ = true;
            } else if (a.timing.restart == SmilTiming::Restart::Always) {
                std::vector<double> begins;
                instances(a, true, begins);
                if (!begins.empty() && begins.back() > t) animating_ = true;
            }
        }

        if (!a.valid) continue;
        SmilInterval iv;
        double activeTime = 0;
        bool frozen = false;
        if (a.hasCurrent && a.begun) {
            iv = a.current;
            activeTime = t - iv.begin;
        } else if (a.timing.freeze && !a.past.empty()) {
            iv = a.past.back();
            activeTime = iv.end - iv.begin;
            frozen = true;
        } else {
            continue;
        }
        Element* target = targetOf(r.el);
        if (!target) continue;
        Part part{&a, iv.begin, 0, 0, a.version};
        a.timing.place(activeTime, frozen, part.iteration, part.progress);
        Target& into = next[target];
        into.nodeId = target->nodeId();
        if (a.tag == Tag::Motion) {
            into.motionParts.push_back(part);
            continue;
        }
        const auto same = std::find_if(into.values.begin(), into.values.end(),
                                       [&](const Value& v) { return v.name == a.name; });
        if (same != into.values.end()) {
            same->parts.push_back(part);
        } else {
            Value v;
            v.name = a.name;
            v.style = isStyleName(a.name) || isLayoutSize(target, a.name);
            v.parts.push_back(part);
            into.values.push_back(std::move(v));
        }
    }

    const auto later = [](const Part& a, const Part& b) {
        return a.begin != b.begin ? a.begin < b.begin : before(a.animation->element, b.animation->element);
    };
    const auto repaint = [this](Element* el) {
        el->notePaintChanged();
        doc_.markPaintDirty();
        changed_ = true;
    };
    // The element and what is below and beside it may match other rules.
    const auto rematch = [this](Element* el) {
        el->markPaintDirty();
        if (doc_.siblingQualifiers()) el->markLaterSiblingsDirty();
    };
    const auto restyle = [this](Element* el) {
        el->markInlineStyleDirty();
        changed_ = true;
    };

    for (auto& [key, target] : next) {
        Element* el = const_cast<Element*>(key);
        const auto was = targets_.find(key);
        Target* old = was != targets_.end() && was->second.nodeId == target.nodeId ? &was->second : nullptr;
        if (target.motionParts.size() > 1) std::stable_sort(target.motionParts.begin(), target.motionParts.end(), later);
        if (old && old->motionParts == target.motionParts) {
            std::copy(old->motion, old->motion + 6, target.motion);
        } else if (!target.motionParts.empty()) {
            composeMotion(target);
            repaint(el);
        }
        for (Value& v : target.values) {
            if (v.parts.size() > 1) std::stable_sort(v.parts.begin(), v.parts.end(), later);
            const Value* before = nullptr;
            if (old)
                for (const Value& o : old->values)
                    if (o.name == v.name) before = &o;
            if (v.style) {
                // Made in the resolve, over the style the cascade gives.
                if (before) v.text = before->text;
                if (!before || before->parts != v.parts) restyle(el);
                continue;
            }
            v.base = attributeNoCase(el, v.name);
            if (before && before->parts == v.parts && before->base == v.base) {
                v.text = before->text;
                continue;
            }
            if (isTransformName(v.name)) {
                v.text = composeTransform(v, v.base);
            } else {
                const auto& style = el->computedStyle();
                const auto size = style.find("font-size"), color = style.find("color");
                v.text = compose(v, v.base, size != style.end() ? size->second : std::string(),
                                 color != style.end() ? color->second : std::string());
            }
            if (before && before->text == v.text) continue;
            repaint(el);
            if (v.name == "class") rematch(el);
        }
    }
    // What nothing animates any more goes back to its base value.
    for (const auto& [key, old] : targets_) {
        auto* el = static_cast<Element*>(doc_.resolveNode(key, old.nodeId));
        if (!el) continue;
        const auto now2 = next.find(key);
        const Target* cur = now2 != next.end() ? &now2->second : nullptr;
        if (!old.motionParts.empty() && (!cur || cur->motionParts.empty())) repaint(el);
        for (const Value& v : old.values) {
            const bool still = cur && std::any_of(cur->values.begin(), cur->values.end(),
                                                  [&](const Value& c) { return c.name == v.name; });
            if (still) continue;
            if (v.style) restyle(el);
            else repaint(el);
            if (v.name == "class") rematch(el);
        }
    }
    targets_ = std::move(next);

    int classes = 0;
    for (const auto& [key, target] : targets_)
        classes += static_cast<int>(std::count_if(target.values.begin(), target.values.end(),
                                                  [](const Value& v) { return v.name == "class"; }));
    animatedClassCount += classes - classes_;
    classes_ = classes;
}

bool SvgAnimations::takeChanged() {
    const bool c = changed_;
    changed_ = false;
    return c;
}

const std::string* SvgAnimations::attribute(const Element* el, std::string_view name) const {
    if (targets_.empty()) return nullptr;
    const auto it = targets_.find(el);
    if (it == targets_.end() || it->second.nodeId != el->nodeId()) return nullptr;
    for (const Value& v : it->second.values)
        if (!v.text.empty() && sameNoCase(v.name, name)) return &v.text;
    return nullptr;
}

const double* SvgAnimations::motion(const Element* el) const {
    if (targets_.empty()) return nullptr;
    const auto it = targets_.find(el);
    if (it == targets_.end() || it->second.nodeId != el->nodeId() || it->second.motionParts.empty()) return nullptr;
    return it->second.motion;
}

bool SvgAnimations::animatesStyle(const Element* el) const {
    if (targets_.empty()) return false;
    const auto it = targets_.find(el);
    return it != targets_.end() && it->second.nodeId == el->nodeId() &&
           std::any_of(it->second.values.begin(), it->second.values.end(), [](const Value& v) { return v.style; });
}

void SvgAnimations::applyStyle(Element* el, htmlayout::css::ComputedStyle& style) {
    if (targets_.empty()) return;
    const auto it = targets_.find(el);
    if (it == targets_.end() || it->second.nodeId != el->nodeId()) return;
    for (Value& v : it->second.values) {
        if (!v.style) continue;
        const auto text = [&style](const char* name) {
            const auto f = style.find(name);
            return f != style.end() ? f->second : std::string();
        };
        std::string base = text(v.name.c_str());
        if (base.empty()) base = attributeNoCase(el, v.name);
        std::string value = compose(v, base, text("font-size"), text("color"));
        if (value.empty()) continue;
        if (takesPx(v.name)) {
            const char last = value.back();
            if (std::isdigit(static_cast<unsigned char>(last)) || last == '.') value += "px";
        }
        v.text = value;
        style[v.name] = std::move(value);
    }
}

void SvgAnimations::noteEvent(Element* target, const Event& event) {
    if (list_.empty() || !target) return;
    bool any = false;
    const auto reaches = [&](const Element* base) {
        if (!base) return false;
        for (const Element* p = target; p; p = p->parentElement()) {
            if (p == base) return true;
            if (!event.bubbles()) return false;
        }
        return false;
    };
    const auto* key = dynamic_cast<const KeyboardEvent*>(&event);
    for (const auto& a : list_) {
        Element* el = live(*a);
        if (!el) continue;
        if (!a->version) parse(*a, el);   // an event before the first sample
        for (const bool begin : {true, false}) {
            for (const SmilCondition& c : begin ? a->timing.begin : a->timing.end) {
                if (c.kind == SmilCondition::Kind::Key) {
                    if (!key || event.type() != "keydown" || key->key() != c.event) continue;
                } else if (c.kind != SmilCondition::Kind::Event || c.event != event.type() ||
                           !reaches(c.id.empty() ? targetOf(el) : elementById(c.id))) {
                    continue;
                }
                (begin ? a->pendingBegins : a->pendingEnds).push_back(c.offset);
                any = true;
            }
        }
    }
    if (any) doc_.markPaintDirty();
}

std::vector<SvgAnimations::Fired> SvgAnimations::takeEvents() {
    std::vector<Fired> out;
    for (const PendingFire& f : fired_) {
        Node* n = doc_.resolveNode(f.element, f.nodeId);
        if (n && doc_.ownsNode(n)) out.push_back({static_cast<Element*>(n), f.type, f.repeat});
    }
    fired_.clear();
    return out;
}

// ---------------------------------------------------------------------------
// SVGSVGElement and SVGAnimationElement
// ---------------------------------------------------------------------------

void SvgAnimations::setPaused(const Element* svg, bool paused, double now) {
    const Element* root = svg ? timeRoot(svg) : nullptr;
    if (!root) return;
    Container& c = containerOf(root, now);
    if (c.paused == paused) return;
    if (paused) c.pausedAt = c.time(now);
    else c.start = now - c.pausedAt;
    c.paused = paused;
    doc_.markPaintDirty();
}

bool SvgAnimations::paused(const Element* svg) const {
    const Container* c = findContainer(svg);
    return c && c->paused;
}

void SvgAnimations::setCurrentTime(const Element* svg, double seconds, double now) {
    const Element* root = svg ? timeRoot(svg) : nullptr;
    if (!root || !std::isfinite(seconds)) return;
    Container& c = containerOf(root, now);
    const double t = std::max(0.0, seconds * 1000.0);
    const bool back = t < c.sampled;
    c.pausedAt = t;
    c.start = now - t;
    c.sampled = t;
    for (const auto& a : list_) {
        const Element* el = live(*a);
        if (!el || timeRoot(el) != root) continue;
        a->hold();
        if (back) rewind(*a, t);
    }
    doc_.markPaintDirty();
}

double SvgAnimations::currentTime(const Element* svg, double now) const {
    const Container* c = findContainer(svg);
    return c ? std::max(0.0, c->time(now)) / 1000.0 : 0.0;
}

void SvgAnimations::beginAt(const Element* animation, double offset, double) {
    if (Animation* a = find(animation)) {
        a->pendingBegins.push_back(offset * 1000.0);
        doc_.markPaintDirty();
    }
}

void SvgAnimations::endAt(const Element* animation, double offset, double) {
    if (Animation* a = find(animation)) {
        a->pendingEnds.push_back(offset * 1000.0);
        doc_.markPaintDirty();
    }
}

double SvgAnimations::startTime(const Element* animation) const {
    const Animation* a = find(animation);
    return a && a->hasCurrent ? asFloat(a->current.begin / 1000.0) : std::numeric_limits<double>::quiet_NaN();
}

double SvgAnimations::simpleDuration(const Element* animation) {
    Animation* a = find(animation);
    if (!a) return std::numeric_limits<double>::quiet_NaN();
    if (Element* el = live(*a); el && !a->version) parse(*a, el);
    return std::isfinite(a->timing.dur) ? asFloat(a->timing.dur / 1000.0) : std::numeric_limits<double>::quiet_NaN();
}

} // namespace bro::dom
