#pragma once
// The length units that take more than a font size to know: those of the query
// container (cqw to cqmax), of the line (lh, rlh) and of the font's own
// measures (cap, ic, and the root's rcap, ric, rex, rch); and vi and vb where
// lines run down the page. A computed style has them in px.
#include "css/computed_style.h"

namespace htmlayout::layout { struct TextMetrics; }

namespace bro::dom {

class Document;
class Element;

// What the fonts are measured by while styles are computed on this thread; it
// is declared after the metrics, which it forgets when their owner goes.
// Without any the usual proportions of a font stand in.
struct StyleTextMetricsScope {
    StyleTextMetricsScope() = default;
    StyleTextMetricsScope(const StyleTextMetricsScope&) = delete;
    StyleTextMetricsScope& operator=(const StyleTextMetricsScope&) = delete;
    ~StyleTextMetricsScope() { use(nullptr); }
    void use(htmlayout::layout::TextMetrics* metrics);

private:
    htmlayout::layout::TextMetrics* used_ = nullptr;
};

// Of `style`, being computed for `elem`, or with `ofBox` for a pseudo-element
// of it, whose container `elem` itself may be. Both take the viewport and the
// root's font size from css/length.h.
//
// First font-size and line-height, whose units are the parent's.
void resolveFontUnits(Document& doc, Element* elem, htmlayout::css::ComputedStyle& style,
                      const htmlayout::css::ComputedStyle* parentStyle, bool ofBox = false);
// Then, font-size being in px, every other property.
void resolveContextUnits(Document& doc, Element* elem, htmlayout::css::ComputedStyle& style, bool ofBox = false);

// How often on this thread the two took a value from outside the element and
// what it inherits (its container, the root's line). A style they did it for is
// no other element's, and not its own at the next pass.
unsigned long long outsideUnitUses();

}  // namespace bro::dom
