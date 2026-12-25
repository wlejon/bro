#include "layout/highlight_paint.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/highlight_registry.h"
#include "dom/text_node.h"
#include "layout/css_shadow.h"
#include "layout/draw_traversal_internal.h"
#include "layout/pseudo_style.h"
#include "render/shaped_run.h"

#include <algorithm>
#include <cstdlib>
#include <optional>
#include <utility>

namespace bro::layout {

struct HighlightLook {
    std::optional<bromath::Color> background, color;
    std::vector<TextDecoration> decorations;
    std::vector<CssShadow> shadows;

    bool paintsNothing() const { return !background && !color && decorations.empty() && shadows.empty(); }
    // What `under` sets and this does not.
    void fillFrom(const HighlightLook& under) {
        if (!background) background = under.background;
        if (!color) color = under.color;
        if (decorations.empty()) decorations = under.decorations;
        if (shadows.empty()) shadows = under.shadows;
    }
};

namespace {

using ComputedStyle = htmlayout::css::ComputedStyle;
using LookRef = std::shared_ptr<const HighlightLook>;

const std::string& value(const ComputedStyle& s, const char* prop) {
    static const std::string none;
    const auto it = s.find(prop);
    return it == s.end() ? none : it->second;
}

bool isCurrentColor(const std::string& v) { return v == "currentcolor" || v == "currentColor"; }

// What the rules for ::`pseudo` on `elem` itself set. A property the pseudo
// has only by inheritance or as its initial value is not set.
HighlightLook ownLook(dom::Element* elem, const std::string& pseudo, int viewportW, int viewportH) {
    HighlightLook look;
    const ComputedStyle style = resolveStyledPseudo(elem, pseudo);
    if (style.empty()) return look;
    const ComputedStyle& base = elem->computedStyle();

    const auto differs = [&](const char* prop) {
        const std::string& v = value(style, prop);
        return !v.empty() && v != value(base, prop);
    };
    bromath::Color c;
    if (differs("color") && pseudoColor(style, "color", c)) look.color = c;
    if (differs("-webkit-text-fill-color") && !isCurrentColor(value(style, "-webkit-text-fill-color")) &&
        pseudoColor(style, "-webkit-text-fill-color", c))
        look.color = c;
    if (isCurrentColor(value(style, "background-color"))) look.background = styleCurrentColor(style);
    else if (pseudoColor(style, "background-color", c) && c.a > 0) look.background = c;
    const float size = std::strtof(value(style, "font-size").c_str(), nullptr);
    look.decorations = textDecorations(&style, nullptr, size > 0 ? size : 16.0f);
    if (differs("text-shadow") && value(style, "text-shadow") != "none") {
        look.shadows = parseCssShadowList(value(style, "text-shadow"), styleCurrentColor(style), 3,
                                          shadowLengthContext(elem, style, viewportW, viewportH));
        std::erase_if(look.shadows, [](const CssShadow& s) { return s.inset; });
    }
    return look;
}

// The looks worked out for one state of a document. Highlight pseudo-elements
// inherit from the same one of the parent element, so an ancestor's is asked
// for by everything below it.
struct LookCache {
    const dom::Document* doc = nullptr;
    uint64_t epoch = 0, sheets = 0;
    int viewportW = 0, viewportH = 0;
    std::map<std::pair<uint32_t, std::string>, LookRef> looks;
};

LookRef lookOf(LookCache& cache, dom::Element* elem, const std::string& pseudo) {
    std::vector<dom::Element*> chain;
    LookRef above = std::make_shared<HighlightLook>();
    for (dom::Element* e = elem; e; e = e->layoutParent()) {
        const auto it = cache.looks.find({e->nodeId(), pseudo});
        if (it != cache.looks.end()) {
            above = it->second;
            break;
        }
        chain.push_back(e);
    }
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        auto look = std::make_shared<HighlightLook>(ownLook(*it, pseudo, cache.viewportW, cache.viewportH));
        look->fillFrom(*above);
        above = std::move(look);
        cache.looks[{(*it)->nodeId(), pseudo}] = above;
    }
    return above;
}

LookRef layerLook(const dom::HighlightRegistry::Layer& layer, dom::Element* parent, int viewportW, int viewportH) {
    static thread_local LookCache cache;
    dom::Document* doc = parent->document();
    const uint64_t epoch = doc->mutationEpoch(), sheets = doc->cascade().generation();
    if (cache.doc != doc || cache.epoch != epoch || cache.sheets != sheets || cache.viewportW != viewportW ||
        cache.viewportH != viewportH) {
        cache.looks.clear();
        cache.doc = doc;
        cache.epoch = epoch;
        cache.sheets = sheets;
        cache.viewportW = viewportW;
        cache.viewportH = viewportH;
    }
    // (htmlayout names ::highlight(x) "highlight:x".)
    const auto styled = [&](const std::string& pseudo) -> LookRef {
        return doc->cascade().hasPseudoElementRules(pseudo) ? lookOf(cache, parent, pseudo) : nullptr;
    };
    LookRef named = styled("highlight:" + layer.name);
    LookRef typed;
    if (layer.type == dom::HighlightType::SpellingError) typed = styled("spelling-error");
    if (layer.type == dom::HighlightType::GrammarError) typed = styled("grammar-error");
    if (!typed || !named) return named ? named : typed;
    auto both = std::make_shared<HighlightLook>(*named);
    both->fillFrom(*typed);
    return both;
}

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

// For each byte offset into `src`, the offset in `shown` it is drawn at.
// `shown` is `src` with white space collapsed or dropped, soft hyphens gone,
// its case changed and perhaps a hyphen added; where it is something else, the
// offsets are in proportion.
std::vector<int> shownOffsets(std::string_view src, std::string_view shown) {
    std::vector<int> at(src.size() + 1, 0);
    size_t i = 0, j = 0;
    bool aligned = true;
    while (i < src.size()) {
        at[i] = static_cast<int>(j);
        if (j < shown.size() && lower(src[i]) == lower(shown[j])) {
            ++i;
            ++j;
        } else if (isSpace(src[i])) {
            if (j < shown.size() && shown[j] == ' ') ++j;
            ++i;
        } else if (src[i] == '\xC2' && i + 1 < src.size() && src[i + 1] == '\xAD') {
            at[i + 1] = static_cast<int>(j);
            i += 2;
        } else {
            aligned = false;
            break;
        }
    }
    if (!aligned)
        for (size_t k = 0; k < src.size(); ++k)
            at[k] = static_cast<int>(static_cast<double>(k) / static_cast<double>(src.size()) * static_cast<double>(shown.size()) + 0.5);
    at[src.size()] = static_cast<int>(shown.size());
    return at;
}

// Far enough past a line that nothing it paints is clipped there.
constexpr float kBeyond = 10000.0f;

}  // namespace

HighlightedText::HighlightedText(const dom::TextNode* text, dom::Element* parent, int viewportW, int viewportH) {
    if (!text || !parent || !parent->document()) return;
    const dom::HighlightRegistry* reg = dom::HighlightRegistry::find(parent->document());
    const auto* covered = reg ? reg->spansOf(text) : nullptr;
    if (!covered) return;
    for (const auto& s : *covered) {
        auto it = looks_.find(s.layer);
        if (it == looks_.end())
            it = looks_.emplace(s.layer, layerLook(reg->layers()[s.layer], parent, viewportW, viewportH)).first;
        if (it->second && !it->second->paintsNothing()) spans_.push_back({s.start, s.end, s.layer});
    }
    if (spans_.empty()) return;
    source_ = text->data();
    std::sort(spans_.begin(), spans_.end(), [](const Span& a, const Span& b) { return a.start < b.start; });
    int reach = 0;
    for (const Span& s : spans_) reach_.push_back(reach = std::max(reach, s.end));
}

void HighlightedText::add(std::string_view shown, float x, float baseline, float top, float height, int srcStart, int srcEnd) {
    Line line{std::string(shown), x, baseline, top, height, {}};
    const int size = static_cast<int>(source_.size());
    srcStart = std::clamp(srcStart, 0, size);
    srcEnd = std::clamp(srcEnd, srcStart, size);
    std::vector<int> at;
    const auto after = std::lower_bound(spans_.begin(), spans_.end(), srcEnd,
                                        [](const Span& s, int offset) { return s.start < offset; });
    for (size_t k = static_cast<size_t>(after - spans_.begin()); k-- > 0;) {
        if (reach_[k] <= srcStart) break;
        const Span& s = spans_[k];
        if (s.end <= srcStart) continue;
        if (at.empty())
            at = shownOffsets(std::string_view(source_).substr(static_cast<size_t>(srcStart), static_cast<size_t>(srcEnd - srcStart)), shown);
        const int from = at[static_cast<size_t>(std::max(s.start, srcStart) - srcStart)];
        const int to = at[static_cast<size_t>(std::min(s.end, srcEnd) - srcStart)];
        if (from < to) line.spans.push_back({from, to, s.layer});
    }
    lines_.push_back(std::move(line));
}

std::vector<HighlightedText::Piece> HighlightedText::piecesOf(const Line& line, render::Renderer* renderer,
                                                              const render::FontRef& font, float letterSpacing,
                                                              float wordSpacing) const {
    std::vector<Piece> pieces;
    if (line.spans.empty()) return pieces;
    // As the line itself is shaped when it is drawn.
    const render::ShapedRun* run = renderer->shapeText(line.shown, font, letterSpacing != 0.0f);
    if (!run) return pieces;
    for (const auto& c : run->clusterList({letterSpacing, wordSpacing})) {
        std::vector<uint32_t> layers;
        for (const Span& s : line.spans)
            if (static_cast<size_t>(s.start) < c.byteEnd && static_cast<size_t>(s.end) > c.byteStart) layers.push_back(s.layer);
        std::sort(layers.begin(), layers.end());
        layers.erase(std::unique(layers.begin(), layers.end()), layers.end());
        // The space letter-spacing puts after a cluster is that cluster's.
        if (!pieces.empty()) pieces.back().x1 = c.x;
        if (pieces.empty() || pieces.back().layers != layers) {
            pieces.push_back({c.x, c.x + c.advance, c.byteStart, c.byteEnd, std::move(layers)});
            continue;
        }
        Piece& last = pieces.back();
        last.x1 = c.x + c.advance;
        last.byteStart = std::min(last.byteStart, c.byteStart);
        last.byteEnd = std::max(last.byteEnd, c.byteEnd);
    }
    return pieces;
}

void HighlightedText::draw(render::Renderer* renderer, const render::FontRef& font, float letterSpacing, float wordSpacing,
                           const DrawLine& drawLine, const DrawDecorations& drawDecorations) const {
    std::vector<std::vector<Piece>> pieces;
    for (const Line& line : lines_) pieces.push_back(piecesOf(line, renderer, font, letterSpacing, wordSpacing));

    // Each layer over a line as the stretches it covers unbroken.
    const auto eachStretch = [this](const std::vector<Piece>& of, const auto& fn) {
        for (const auto& entry : looks_) {
            const uint32_t layer = entry.first;
            for (size_t i = 0; i < of.size(); ++i) {
                const auto has = [&](const Piece& p) { return std::binary_search(p.layers.begin(), p.layers.end(), layer); };
                if (!has(of[i])) continue;
                size_t last = i;
                while (last + 1 < of.size() && has(of[last + 1])) ++last;
                fn(*entry.second, of[i], of[last]);
                i = last;
            }
        }
    };

    for (size_t n = 0; n < lines_.size(); ++n) {
        const Line& line = lines_[n];
        eachStretch(pieces[n], [&](const HighlightLook& l, const Piece& a, const Piece& b) {
            if (l.background) renderer->fillRect(line.x + a.x0, line.top, b.x1 - a.x0, line.height, *l.background);
        });
    }

    for (size_t n = 0; n < lines_.size(); ++n) {
        const Line& line = lines_[n];
        const std::vector<Piece>& of = pieces[n];

        for (const Piece& p : of)
            for (const uint32_t layer : p.layers) {
                const auto& shadows = look(layer).shadows;
                for (auto s = shadows.rbegin(); s != shadows.rend(); ++s)
                    renderer->drawTextEx(std::string_view(line.shown).substr(p.byteStart, p.byteEnd - p.byteStart),
                                         line.x + p.x0 + s->dx, line.baseline + s->dy, font, s->color, letterSpacing,
                                         s->blur, wordSpacing);
            }

        // The colour of the topmost highlight that sets one.
        const auto inkOf = [&](const Piece& p) -> const bromath::Color* {
            for (auto it = p.layers.rbegin(); it != p.layers.rend(); ++it)
                if (look(*it).color) return &*look(*it).color;
            return nullptr;
        };
        if (std::none_of(of.begin(), of.end(), [&](const Piece& p) { return inkOf(p) != nullptr; })) {
            drawLine(line.shown, line.x, line.baseline, nullptr);
        } else {
            // The whole line once per colour, each time through a clip to the
            // pieces that have it: a glyph stands where it does unhighlighted.
            for (size_t i = 0; i < of.size(); ++i) {
                const bromath::Color* ink = inkOf(of[i]);
                size_t last = i;
                while (last + 1 < of.size() && inkOf(of[last + 1]) == ink) ++last;
                const float left = i == 0 ? line.x - kBeyond : line.x + of[i].x0;
                const float right = last + 1 == of.size() ? line.x + of[last].x1 + kBeyond : line.x + of[last].x1;
                renderer->save();
                renderer->setClip(left, line.top - kBeyond, right - left, line.height + 2 * kBeyond);
                drawLine(line.shown, line.x, line.baseline, ink);
                renderer->restore();
                i = last;
            }
        }

        eachStretch(of, [&](const HighlightLook& l, const Piece& a, const Piece& b) {
            if (!l.decorations.empty()) drawDecorations(l.decorations, line.x + a.x0, line.baseline, b.x1 - a.x0);
        });
    }
}

} // namespace bro::layout
