#pragma once

// SVG's own animation (SMIL): <animate>, <set>, <animateTransform> and
// <animateMotion> of one document.
//
// ONE CLOCK. A document samples its animations at the start of each style
// resolve, at the time its CSS and Web Animations are sampled at
// (Document::resolveStyles), and the document's WebAnimationManager keeps the
// frames coming while one of them has something to change (its tick asks
// animating()) and delivers beginEvent, endEvent and repeatEvent. Each
// outermost <svg> is a time container: its clock starts when it is first
// sampled and can be paused and set by itself.
//
// WHERE VALUES GO. An animated attribute is not written to the element: what
// draws reads it through layout::svgcommon::attrOf, which asks attribute()
// first, so getAttribute and baseVal keep the base value. An animated style
// property is laid over the computed style in the resolve, below the Web
// Animations (applyStyle). <animateMotion> gives a matrix of its own, which
// goes before the element's transform.
//
// Used on the thread the document is used on.

#include "dom/svg_animation_timing.h"
#include "dom/svg_animation_values.h"

#include <css/cascade.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::dom {

class Document;
class Element;
class Event;

/// ANIMATE, SET, ANIMATETRANSFORM and ANIMATEMOTION, in any case.
bool isSvgAnimationTag(std::string_view tag);

class SvgAnimations {
public:
    explicit SvgAnimations(Document& doc);
    ~SvgAnimations();
    SvgAnimations(const SvgAnimations&) = delete;
    SvgAnimations& operator=(const SvgAnimations&) = delete;

    /// An animation element this document now owns.
    void note(Element* el);

    /// Bring every animation to `nowMs`, marking the elements whose values
    /// moved.
    void sample(double nowMs);
    /// A later sample gives something else, with nothing more happening.
    bool animating() const { return animating_; }
    /// Whether a sample since this was last asked moved anything.
    bool takeChanged();
    /// The document has animation elements in its tree.
    bool any() const { return any_; }

    /// The animated value of an attribute (its name in any case), or null.
    const std::string* attribute(const Element* el, std::string_view name) const;
    /// The animated `class`, which may be empty, or null.
    const std::string* classOf(const Element* el) const;
    /// The matrix (a b c d e f) of the element's <animateMotion>s, or null.
    const double* motion(const Element* el) const;
    /// Some property of `el`'s style is animated.
    bool animatesStyle(const Element* el) const;
    void applyStyle(Element* el, htmlayout::css::ComputedStyle& style);

    /// An event was dispatched at `target`: begin and end conditions that
    /// name it.
    void noteEvent(Element* target, const Event& event);

    struct Fired {
        Element* element = nullptr;   // alive when taken
        const char* type = nullptr;   // "beginEvent", "endEvent", "repeatEvent"
        int repeat = 0;
    };
    std::vector<Fired> takeEvents();

    // ---- SVGSVGElement and SVGAnimationElement ------------------------------
    // `svg` may be any element in the outermost <svg>. Times in seconds.
    void setPaused(const Element* svg, bool paused, double nowMs);
    bool paused(const Element* svg) const;
    void setCurrentTime(const Element* svg, double seconds, double nowMs);
    double currentTime(const Element* svg, double nowMs) const;
    void beginAt(const Element* animation, double offsetSeconds, double nowMs);
    void endAt(const Element* animation, double offsetSeconds, double nowMs);
    /// NaN where there is no current interval, or no simple duration.
    double startTime(const Element* animation) const;
    double simpleDuration(const Element* animation);
    Element* targetOf(const Element* animation) const;

private:
    enum class Tag : uint8_t { Animate, Set, Transform, Motion };
    struct Animation;
    struct Container {
        uint32_t nodeId = 0;
        double start = 0;       // the clock's time at 0
        bool paused = false;
        double pausedAt = 0;    // the container's own time, while paused
        double sampled = 0;
        double time(double now) const { return paused ? pausedAt : now - start; }
    };
    /// One animation's part in a value: how far it is into which iteration.
    struct Part {
        Animation* animation = nullptr;
        double begin = 0;
        double progress = 0;
        double iteration = 0;
        uint64_t version = 0;
        bool operator==(const Part&) const = default;
    };
    struct Value {
        std::string name;      // lower case
        std::string text;
        std::string base;      // the attribute the text was made over
        std::vector<Part> parts;
        bool style = false;
    };
    struct Target {
        uint32_t nodeId = 0;
        std::vector<Value> values;
        std::vector<Part> motionParts;
        double motion[6] = {1, 0, 0, 1, 0, 0};
    };

    Element* live(const Animation& a) const;
    Animation* find(const Element* el) const;
    Container& containerOf(const Element* root, double now);
    const Container* findContainer(const Element* svg) const;
    static const Element* timeRoot(const Element* el);
    bool connected(const Element* el) const;
    void parse(Animation& a, Element* el);
    void readValues(Animation& a, const std::string& fontSize, const std::string& color);
    void readMotion(Animation& a, Element* el);
    Element* elementById(const std::string& id) const;

    // Timing: the instances a list has now, and the intervals from them.
    void instances(const Animation& a, bool begin, std::vector<double>& out) const;
    bool nextInterval(Animation& a, SmilInterval& out) const;
    bool advance(Animation& a, double t);
    void fire(Animation& a, const char* type, int repeat = 0);
    void rewind(Animation& a, double t);

    SmilValue effect(Animation& a, const Part& part, const SmilValue& under, SmilType type);
    std::string compose(const Value& v, const std::string& base, const std::string& fontSize, const std::string& color);
    std::string composeTransform(const Value& v, const std::string& base);
    void composeMotion(Target& t);

    Document& doc_;
    std::vector<std::unique_ptr<Animation>> list_;
    std::unordered_map<const Element*, Animation*> index_;
    std::unordered_map<const Element*, Container> containers_;
    std::unordered_map<const Element*, Target> targets_;
    struct PendingFire { Element* element; uint32_t nodeId; const char* type; int repeat; };
    std::vector<PendingFire> fired_;
    uint64_t versions_ = 0;
    bool animating_ = false;
    bool changed_ = false;
    bool any_ = false;
    int classes_ = 0;   // this document's part of animatedClassCount
};

} // namespace bro::dom
