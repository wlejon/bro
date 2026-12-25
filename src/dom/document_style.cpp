// The restyle pass: the walk that turns the cascade plus the dirty bits into
// every element's computed style. Focus tracking and the class-change question
// live here too, because both exist only to decide what that walk has to
// re-resolve, as does the runtime <style> reconcile it runs first.
//
// Split out of document.cpp, which had grown past the size this repo keeps its
// translation units to. The computed-style diff this pass and the generated
// content pass share sits in document_internal.h.

#include "dom/document.h"
#include "dom/document_internal.h"
#include "dom/css_transitions.h"
#include "dom/paged_content.h"
#include "dom/web_animations.h"
#include "dom/svg_animation.h"
#include "dom/element_ref_adapter.h"
#include "css/parser.h"
#include "css/color.h"
#include "css/length.h"
#include "css/mathml.h"
#include "css/zoom.h"
#include "layout/formatting_context.h"
#include <algorithm>
#include <cctype>
#include <string_view>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace bro::dom {

void Document::setActiveElement(Element* el) {
    if (focusedElement_ == el) return;
    // A focus change adds/removes :focus (and :focus-within on ancestors)
    // styling and toggles the native input/textarea caret, all of which live
    // in the cached HTML base. Dirty the outgoing and incoming elements so
    // their styles re-resolve and the base is re-recorded; without this the
    // retained-base cache re-presents the stale frame and the focus change
    // doesn't paint until some unrelated restyle (e.g. a :hover) forces a
    // rebuild. The restyle's diff promotes to a relayout if the :focus rules
    // moved geometry.
    // Scoped as :hover is: focus re-matches the element itself, and below it
    // only the elements a rule naming a focus pseudo-class in a qualifier
    // that can name it could be the subject of (`.vlist:focus-visible
    // .vlist-row.cursor`: the cursor row, not every row). :focus-within
    // re-matches the ancestors, each scoped the same way.
    const bool focusSiblingScope = cascade_.focusAffectsSiblings();
    auto mark = [this, focusSiblingScope](Element* e) {
        e->markStyleDirty();
        if (cascade_.focusInvalidatesDescendants(e->tagName(), e->getAttribute("id"), e->getAttribute("class"))) {
            e->markFocusScopeDirty();
            if (focusSiblingScope && e->parentElement())
                e->parentElement()->markFocusScopeDirty();
        }
    };
    for (Element* e : {focusedElement_, el}) {
        if (!e) continue;
        mark(e);
        // The hosts of the shadow trees it is in match :focus with it.
        const bool within = cascade_.usesFocusWithin();
        for (const ShadowRoot* root = e->containingShadowRoot(); root && root->host();
             root = root->host()->containingShadowRoot()) {
            mark(root->host());
            if (within)
                for (Element* a = root->host()->parentElement(); a; a = a->parentElement()) mark(a);
        }
        if (within)
            for (Element* a = e->parentElement(); a; a = a->parentElement()) mark(a);
        invalidateHasAround(e, /*includeSelf=*/false);  // :has(:focus)
    }
    focusedElement_ = el;
    focusVisible_ = el && (s_keyboardModality || isTextEntry(el));
}

void Document::invalidateHasAround(Element* from, bool includeSelf) {
    if (!from || !cascade_.usesHas()) return;
    const bool siblings = cascade_.hasArgsReachSiblings();
    auto check = [this](Element* a) {
        const auto r = cascade_.hasReach(a->tagName(), a->getAttribute("id"), a->getAttribute("class"));
        if (!r.self) return;
        if (r.subtree) a->markPaintDirty();  // itself and what is below it re-match
        else a->markStyleDirty();            // itself
        if (r.siblings)
            if (Element* p = a->parentElement()) p->markPaintDirty();
    };
    auto earlierSiblings = [&](Element* a) {
        Node* p = a->parentNode();
        if (!p) return;
        for (Node* s : p->childNodes()) {
            if (s == a) break;
            if (s->nodeType() == NodeType::Element) check(static_cast<Element*>(s));
        }
    };
    if (siblings && !includeSelf) earlierSiblings(from);
    for (Element* a = includeSelf ? from : from->parentElement(); a; a = a->parentElement()) {
        check(a);
        if (siblings) earlierSiblings(a);
    }
}

bool Document::isTextEntry(const Element* el) {
    std::string tag = el->tagName();
    for (auto& c : tag) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (tag == "textarea") return true;
    if (tag == "input") {
        std::string type = el->getAttribute("type");
        for (auto& c : type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        static const char* const kNotText[] = {"button", "submit", "reset", "checkbox", "radio", "range",
                                              "color", "file", "image", "hidden"};
        for (const char* t : kNotText) if (type == t) return false;
        return true;
    }
    return el->hasAttribute("contenteditable") && el->getAttribute("contenteditable") != "false";
}

namespace {

// light-dark(<light>, <dark>) resolves at computed-value time to one of its
// two arguments, picked by the element's used colour scheme. The cascade
// hands values over as text, and every consumer (paint, getComputedStyle,
// transitions, inheritance) reads that text, so the pick happens here, on the
// text: each light-dark(...) is replaced by the chosen argument verbatim.
// Replacing it with the argument's text rather than a resolved rgb() keeps
// `currentcolor` inside a branch meaning what it means where it is used.
// Nested calls (a light-dark() inside a branch or inside color-mix()) are
// resolved by repeating until none remain.
bool resolveLightDark(std::string& value, bool dark) {
    static constexpr std::string_view kFn = "light-dark(";
    bool changed = false;
    for (int guard = 0; guard < 64; ++guard) {
        // Case-insensitive search for the function name.
        size_t at = std::string::npos;
        for (size_t i = 0; i + kFn.size() <= value.size(); ++i) {
            bool match = true;
            for (size_t k = 0; k < kFn.size(); ++k) {
                if (std::tolower(static_cast<unsigned char>(value[i + k])) != kFn[k]) {
                    match = false;
                    break;
                }
            }
            // Not the tail of a longer identifier (`my-light-dark(`).
            if (match && i > 0) {
                const unsigned char p = static_cast<unsigned char>(value[i - 1]);
                if (std::isalnum(p) || p == '-' || p == '_') match = false;
            }
            if (match) { at = i; break; }
        }
        if (at == std::string::npos) break;

        // Split the arguments at the top-level comma, find the closing paren.
        const size_t open = at + kFn.size();
        int depth = 0;
        size_t comma = std::string::npos, close = std::string::npos;
        for (size_t i = open; i < value.size(); ++i) {
            const char c = value[i];
            if (c == '(') ++depth;
            else if (c == ')') {
                if (depth == 0) { close = i; break; }
                --depth;
            } else if (c == ',' && depth == 0 && comma == std::string::npos) {
                comma = i;
            }
        }
        if (close == std::string::npos || comma == std::string::npos) break;  // malformed: leave it

        auto trim = [](std::string_view s) {
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
            return std::string(s);
        };
        const std::string_view whole(value);
        std::string pick = dark ? trim(whole.substr(comma + 1, close - comma - 1))
                                : trim(whole.substr(open, comma - open));
        value.replace(at, close + 1 - at, pick);
        changed = true;
    }
    return changed;
}

// The CSS Color 4 §6.2 system colours and their deprecated §6.2.1 aliases,
// lowercase. htmlayout's parser holds their light and dark values; this list
// only says which identifiers to hand it.
bool isSystemColorName(std::string_view lower) {
    static constexpr std::string_view kNames[] = {
        "accentcolor", "accentcolortext", "activetext", "buttonborder", "buttonface",
        "buttontext", "canvas", "canvastext", "field", "fieldtext", "graytext",
        "highlight", "highlighttext", "linktext", "mark", "marktext", "selecteditem",
        "selecteditemtext", "visitedtext",
        "activeborder", "activecaption", "appworkspace", "background", "buttonhighlight",
        "buttonshadow", "captiontext", "inactiveborder", "inactivecaption",
        "inactivecaptiontext", "infobackground", "infotext", "menu", "menutext",
        "scrollbar", "threeddarkshadow", "threedface", "threedhighlight",
        "threedlightshadow", "threedshadow", "window", "windowframe", "windowtext",
    };
    for (std::string_view n : kNames)
        if (n == lower) return true;
    return false;
}

// Properties whose values may hold a <color>. Only these are scanned for
// system colours, since the same words are ordinary identifiers elsewhere
// (`animation-name: highlight`, `transition-property: background`).
bool isColorBearingProperty(std::string_view prop) {
    if (prop == "color-scheme") return false;
    if (prop.find("color") != std::string_view::npos) return true;
    static constexpr std::string_view kProps[] = {
        "background", "background-image", "border", "border-top", "border-right",
        "border-bottom", "border-left", "outline", "box-shadow", "text-shadow",
        "fill", "stroke", "text-decoration", "column-rule", "filter",
    };
    for (std::string_view p : kProps)
        if (p == prop) return true;
    return false;
}

// Replace every system colour keyword in `value` with the rgb() it has in
// the used colour scheme, the way light-dark() is replaced by its branch, so
// paint, getComputedStyle, transitions and inheritance see the scheme's
// colour. Quoted strings and url() bodies are skipped, as are identifiers
// that name a function or are part of a longer one (`--canvas`).
bool resolveSystemColors(std::string& value, htmlayout::css::ColorScheme scheme) {
    auto identChar = [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '_'; };
    bool changed = false;
    size_t i = 0;
    while (i < value.size()) {
        const unsigned char c = static_cast<unsigned char>(value[i]);
        if (c == '"' || c == '\'') {
            size_t j = value.find(static_cast<char>(c), i + 1);
            i = j == std::string::npos ? value.size() : j + 1;
            continue;
        }
        if (!identChar(c)) { ++i; continue; }
        size_t j = i;
        while (j < value.size() && identChar(static_cast<unsigned char>(value[j]))) ++j;
        // Lowercased into a stack buffer: the longest system colour name is
        // 19 characters, and most identifiers here are much shorter.
        char buf[24];
        const size_t len = j - i;
        const bool fits = len < sizeof(buf);
        if (fits) {
            for (size_t k = 0; k < len; ++k)
                buf[k] = static_cast<char>(std::tolower(static_cast<unsigned char>(value[i + k])));
        }
        const std::string_view lower = fits ? std::string_view(buf, len) : std::string_view();
        if (j < value.size() && value[j] == '(') {
            if (lower == "url") {  // an unquoted url() body is not colour text
                size_t close = value.find(')', j);
                i = close == std::string::npos ? value.size() : close + 1;
            } else {
                i = j + 1;
            }
            continue;
        }
        if (!fits || !isSystemColorName(lower)) { i = j; continue; }
        htmlayout::css::ColorContext ctx;
        ctx.scheme = scheme;
        htmlayout::css::Color col;
        if (!htmlayout::css::tryParseColor(std::string(lower), col, ctx)) { i = j; continue; }
        std::string rgb = "rgb(" + std::to_string(col.r) + ", " + std::to_string(col.g) + ", " +
                          std::to_string(col.b) + ")";
        value.replace(i, j - i, rgb);
        i += rgb.size();
        changed = true;
    }
    return changed;
}

void resolveLightDarkValues(htmlayout::css::ComputedStyle& computed,
                            const htmlayout::css::MediaContext* media) {
    // Cheap reject: most styles name no light-dark() at all. Every spelling
    // of the name has a '-' followed by d/D, then "ark(" in some case.
    auto mentions = [](const std::string& v) {
        for (size_t i = v.find('-'); i != std::string::npos; i = v.find('-', i + 1)) {
            if (i + 6 <= v.size() && (v[i + 1] | 0x20) == 'd' && (v[i + 2] | 0x20) == 'a' &&
                (v[i + 3] | 0x20) == 'r' && (v[i + 4] | 0x20) == 'k' && v[i + 5] == '(')
                return true;
        }
        return false;
    };
    // The used scheme, worked out on first need: most styles need it for
    // neither.
    bool haveScheme = false;
    auto scheme = htmlayout::css::ColorScheme::Light;
    auto usedScheme = [&]() {
        if (!haveScheme) {
            haveScheme = true;
            const auto preferred = (media && media->colorScheme == "dark")
                                       ? htmlayout::css::ColorScheme::Dark
                                       : htmlayout::css::ColorScheme::Light;
            auto csIt = computed.find("color-scheme");
            const std::string_view csValue = csIt != computed.end()
                                                 ? std::string_view(csIt->second)
                                                 : std::string_view("normal");
            scheme = htmlayout::css::usedColorScheme(csValue, preferred);
        }
        return scheme;
    };
    for (auto& [prop, val] : computed) {
        // A custom property is a token stream until var() substitutes it into
        // a real property, which is where its colours are resolved.
        if (prop.size() > 1 && prop[0] == '-' && prop[1] == '-') continue;
        if (mentions(val))
            resolveLightDark(val, usedScheme() == htmlayout::css::ColorScheme::Dark);
        // System colours (Canvas, CanvasText, ...) take the same scheme.
        if (isColorBearingProperty(prop)) {
            bool any = false;
            for (unsigned char c : val)
                if (std::isalpha(c)) { any = true; break; }
            if (any) resolveSystemColors(val, usedScheme());
        }
    }
}

// Split a class attribute into its whitespace-separated tokens.
std::vector<std::string> classTokens(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream iss(s);
    std::string t;
    while (iss >> t) out.push_back(t);
    return out;
}

// The elements whose width and height attributes are style (finishComputedStyle).
bool sizedByAttributes(const Element* el) {
    if (isImageButton(el)) return true;
    const std::string_view tag = el->tagName();
    for (std::string_view t : {"svg", "SVG", "foreignobject", "FOREIGNOBJECT", "img", "IMG", "video", "VIDEO",
                               "iframe", "IFRAME", "embed", "EMBED", "object", "OBJECT"})
        if (tag == t) return true;
    return false;
}

// The units, px aside, an <svg>'s width or height may be written in.
bool isLengthUnit(std::string_view unit) {
    for (std::string_view u : {"em", "ex", "ch", "rem", "vw", "vh", "vmin", "vmax", "cm", "mm", "in", "pt", "pc", "Q"})
        if (unit == u) return true;
    return false;
}

bool isDisplayNone(const htmlayout::css::ComputedStyle& s) {
    auto it = s.find("display");
    return it != s.end() && it->second == "none";
}
}  // namespace

void Document::resolveColorSchemeValues(htmlayout::css::ComputedStyle& style) const {
    resolveLightDarkValues(style, hasMediaContext_ ? &mediaContext_ : nullptr);
}

// The computed-value steps bro takes after the cascade: SVG size hints,
// absolute font-size, the colour scheme. Shared by an element's style and
// its starting style, so a transition compares values of one form.
void Document::finishComputedStyle(Element* elem, htmlayout::css::ComputedStyle& computed,
                                   const htmlayout::css::ComputedStyle* parentStyle) {
    // The width and height attributes of <svg> (SVG 2), <img>, <video>, <iframe>,
    // <embed> and <object> (HTML §15.4.3) are presentational hints: they map to the CSS
    // width and height below author-stylesheet priority. When the cascade
    // produced no value, the attribute applies directly — this is what makes
    // `svg { width: 100% }` plus height="180" lay out 180px tall in browsers,
    // rather than deriving the height from an intrinsic aspect ratio.
    {
        const std::string& tag = elem->tagName();
        if (sizedByAttributes(elem)) {
            const double zoom = htmlayout::css::totalZoom(&computed);
            if ((tag == "foreignobject" || tag == "FOREIGNOBJECT") && computed.find("display") == computed.end())
                computed["display"] = "block";
            // The <svg> that is a document fills the viewport where it says no
            // size, and is a block as every root element is.
            const bool svg = tag == "svg" || tag == "SVG";
            const bool svgRoot = svg && elem == documentElement_;
            if (svgRoot) {
                const auto d = computed.find("display");
                if (d == computed.end() || d->second == "inline" || d->second == "inline-block") computed["display"] = "block";
            }
            for (const char* prop : {"width", "height"}) {
                if (computed.find(prop) != computed.end()) continue;
                const std::string& v = elem->getAttribute(prop);
                if (svgRoot && (v.empty() || v == "auto")) computed[prop] = "100%";
                if (v.empty() || v == "auto") continue;
                char* end = nullptr;
                float num = std::strtof(v.c_str(), &end);
                if (end == v.c_str() || num < 0) continue;
                std::string rest(end);
                if (rest == "%")
                    computed[prop] = v;
                else if (rest.empty() || rest == "px")
                    computed[prop] = zoom == 1.0 ? v.substr(0, static_cast<size_t>(end - v.c_str())) + "px"
                                                 : std::to_string(num * zoom) + "px";
                else if (svg && isLengthUnit(rest))
                    computed[prop] = v;
            }
        }
    }

    // font-size computes to px here, whatever it was written in, so all
    // consumers get a usable value. em, % and the relative keywords are of the
    // parent's (already resolved) size, rem of the root's (the initial 16px on
    // <html> itself), vw and vh of the viewport media queries see.
    if (!parentStyle) rootFontSize_ = 16.0f;
    const auto pxOf = [](const htmlayout::css::ComputedStyle& style, float otherwise) {
        const auto it = style.find("font-size");
        if (it == style.end()) return otherwise;
        char* end = nullptr;
        const float v = std::strtof(it->second.c_str(), &end);
        return end != it->second.c_str() && v >= 0 ? v : otherwise;
    };
    const auto inPx = [](float v) {
        std::string s = std::to_string(v);
        s.erase(s.find_last_not_of('0') + 1);
        if (s.back() == '.') s.pop_back();
        return s + "px";
    };
    const auto isPx = [](const std::string& v) {
        return v.size() > 2 && v.compare(v.size() - 2, 2, "px") == 0 && v.find('(') == std::string::npos;
    };
    const auto useLengthBases = [&] {
        htmlayout::css::setLengthViewport(hasMediaContext_ ? mediaContext_.viewportWidth : layoutViewportW_,
                                          hasMediaContext_ ? mediaContext_.viewportHeight : layoutViewportH_);
        htmlayout::css::setLengthRootFontSize(rootFontSize_);
    };
    // math-depth computes to a number, which `font-size: math` scales by.
    int parentDepth = 0, depth = 0;
    if (auto it = computed.find("math-depth"); it != computed.end()) {
        bool compact = false;
        if (parentStyle) {
            if (auto p = parentStyle->find("math-depth"); p != parentStyle->end()) parentDepth = std::atoi(p->second.c_str());
            if (auto p = parentStyle->find("math-style"); p != parentStyle->end()) compact = p->second == "compact";
        }
        depth = htmlayout::css::resolveMathDepth(it->second, parentDepth, compact);
        it->second = std::to_string(depth);
    }
    if (auto fsIt = computed.find("font-size"); fsIt != computed.end() && !fsIt->second.empty()) {
        const std::string& val = fsIt->second;
        const float parentSize = parentStyle ? pxOf(*parentStyle, 16.0f) : 16.0f;
        float size = -1.0f;
        if (std::isalpha(static_cast<unsigned char>(val[0])) && val.find('(') == std::string::npos) {
            static constexpr struct { std::string_view name; float px; } kNamed[] = {
                {"xx-small", 9}, {"x-small", 10}, {"small", 13}, {"medium", 16}, {"large", 18},
                {"x-large", 24}, {"xx-large", 32}, {"xxx-large", 48}};
            for (const auto& named : kNamed)
                if (named.name == val) size = named.px;
            if (val == "smaller") size = parentSize / 1.2f;
            if (val == "larger") size = parentSize * 1.2f;
            if (val == "math") size = parentSize * htmlayout::css::mathDepthScale(parentDepth, depth);
        } else {
            if (!isPx(val)) useLengthBases();
            size = htmlayout::layout::resolveLength(val, parentSize, parentSize);
        }
        if (std::isfinite(size) && size >= 0) {
            // The document element (<html>) defines the rem reference for
            // every descendant. It is resolved first (parentStyle==nullptr),
            // so its size is known before children consume rem.
            // (Before its zoom: a rem length is scaled by the element's own
            // whole zoom, which the root's is part of.)
            if (!parentStyle && size > 0) rootFontSize_ = size / static_cast<float>(htmlayout::css::totalZoom(&computed));
            fsIt->second = inPx(size);
        }
    }
    // The spacings compute to px of the element they are given to, and it is
    // that length its children inherit.
    for (const char* prop : {"letter-spacing", "word-spacing"}) {
        const auto it = computed.find(prop);
        if (it == computed.end() || it->second.empty() || it->second == "normal" || it->second == "0" || isPx(it->second)) continue;
        useLengthBases();
        const float size = pxOf(computed, 16.0f);
        const float v = htmlayout::layout::resolveLength(it->second, size, size);
        if (std::isfinite(v)) it->second = inPx(v);
    }

    computePagedRole(computed, pagedContent_ != nullptr);

    // light-dark() and the system colours: the element's used colour
    // scheme (its color-scheme, weighed against the prefers-color-scheme
    // setting) picks the branch or the colour, before transitions compare
    // old and new values or children inherit.
    resolveColorSchemeValues(computed);
}

namespace {
// Was a class some selector reads (`reads`) added or removed?
template <class Reads>
bool changedClassReads(const std::string& oldCls, const std::string& newCls, Reads reads) {
    auto before = classTokens(oldCls);
    auto after  = classTokens(newCls);
    auto changedOne = [&](const std::vector<std::string>& a,
                          const std::vector<std::string>& b) {
        for (const auto& t : a) {
            if (std::find(b.begin(), b.end(), t) != b.end()) continue;  // unchanged
            if (reads(t)) return true;
        }
        return false;
    };
    return changedOne(before, after) || changedOne(after, before);
}
}  // namespace

bool Document::classChangeAffectsDescendants(const std::string& oldCls,
                                             const std::string& newCls) const {
    return changedClassReads(oldCls, newCls, [this](const std::string& t) { return cascade_.classAffectsDescendants(t); });
}

bool Document::classChangeAffectsSiblings(const std::string& oldCls,
                                          const std::string& newCls) const {
    if (!cascade_.usesSiblingQualifiers()) return false;
    return changedClassReads(oldCls, newCls, [this](const std::string& t) { return cascade_.classAffectsSiblings(t); });
}

bool Document::siblingQualifiers() const { return cascade_.usesSiblingQualifiers(); }

bool Document::hasStyleOverlay(const Element* el) const {
    return (webAnimationManager_ && webAnimationManager_->hasAny(el)) ||
           (svgAnimations_ && svgAnimations_->animatesStyle(el));
}

void Document::resolveStyles() {
    if (!documentElement_) return;
    if (animationClock_) transitionTime_ = animationClock_();
    if (svgAnimations_) {
        svgAnimations_->sample(transitionTime_);
        if (webAnimationManager_) webAnimationManager_->attachSvg(this);
    }
    // A top-layer entry whose element left the tree or lost its required
    // attribute (a dialog's `open` removed by hand) leaves before :modal is
    // matched again.
    pruneTopLayer();
    if (cascade_.usesValidity()) refreshValidity();
    auto styleT0 = std::chrono::steady_clock::now();
    // A new stylesheet can restyle anything, and the elements it now matches
    // were never marked dirty (nobody touched them — the *rules* changed). So a
    // sheet arriving forces a full re-resolve; otherwise a runtime
    // document.head.appendChild(styleEl) would only reach elements that some
    // unrelated change happened to dirty later.
    bool sheetAdded = styleElsDirty_ && reconcileStyleElements();
    // A media-context change (viewport resize, color-scheme flip) rebuilt the
    // cascade: the rules changed under every element, same invalidation as a
    // new sheet.
    if (mediaRebuilt_) { sheetAdded = true; mediaRebuilt_ = false; }
    // Sticky: once a sheet declares `border: inherit` (or any other forced
    // inherit of a non-inherited property), the scoped restyle below can no
    // longer prove a clean subtree, for this document, for good.
    if (cascade_.usesForcedInherit()) forcedInherit_ = true;
    if (sheetAdded && cascade_.usesValidity()) refreshValidity();
    ElementRefAdapter::clearCache();
    restyled_.clear();
    pseudoRestyled_.clear();
    // A new sheet can change what matches anywhere, so it is a selector-level
    // invalidation, not just a re-resolve of the values already matched.
    styleDonors_.clear();
    // A running animation re-resolves its element every frame without anyone
    // marking it (animatingSelf below): put the walk's path to it back.
    if (webAnimationManager_)
        for (Element* e : webAnimationManager_->activeThisTick()) e->notePathDirty(true, false);
    resolveStylesRecursive(documentElement_, nullptr, /*force=*/sheetAdded,
                           /*selectorForce=*/sheetAdded);
    styleDonors_.clear();
    auto genT0 = std::chrono::steady_clock::now();
    resolveGeneratedContent();
    perf_.genContentMs += std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - genT0).count();
    restyled_.clear();
    pseudoRestyled_.clear();
    ElementRefAdapter::clearCache();
    perf_.styleMs += std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - styleT0).count();
}

uint64_t Document::inheritTokenOf(Element* el) {
    if (uint64_t t = el->inheritToken()) return t;
    // The fingerprint: the parent-side inputs of Cascade::resolveMatched (the
    // properties parentPropertyIsRead names, sorted so two maps with the same
    // contents agree, and the custom-property set handed down, by address —
    // the table entry holds the set, so the address cannot be reused while
    // the token names it).
    const auto& cs = el->computedStyle();
    auto vars = cs.varsForChildren();
    std::vector<const std::pair<const std::string, std::string>*> read;
    read.reserve(32);
    for (const auto& kv : cs)
        if (htmlayout::css::Cascade::parentPropertyIsRead(kv.first)) read.push_back(&kv);
    std::sort(read.begin(), read.end(), [](auto* a, auto* b) { return a->first < b->first; });
    std::string& fp = tokenScratch_;
    fp.clear();
    const void* varsAddr = vars.get();
    fp.append(reinterpret_cast<const char*>(&varsAddr), sizeof(varsAddr));
    for (auto* kv : read) {
        fp += kv->first;
        fp += '\x1f';
        fp += kv->second;
        fp += '\x1e';
    }
    auto it = inheritTokens_.find(fp);
    if (it == inheritTokens_.end()) {
        // Bounded: dropping the table only costs a re-intern under a new
        // token (tokens are never reissued, so no stale key can match one).
        if (inheritTokens_.size() >= 4096) inheritTokens_.clear();
        it = inheritTokens_.emplace(fp, InheritTokenEntry{nextInheritToken_++, std::move(vars)}).first;
    }
    el->setInheritToken(it->second.token);
    return it->second.token;
}

void Document::resolveStylesRecursive(Element* elem,
                                       Element* parentEl,
                                       bool force,
                                       bool selectorForce,
                                       bool hoverForce,
                                       bool focusForce,
                                       const Element::StyledPlace* place) {
    const htmlayout::css::ComputedStyle* parentStyle =
        parentEl ? &parentEl->computedStyle() : nullptr;
    // Did a selector input change on this element (class/id/attribute/:hover),
    // or on an ancestor? Either way every rule in this subtree may now match
    // differently, so the subtree has to re-resolve and `selDirty` carries that
    // all the way down — `.dark .btn` can match a grandchild.
    //
    // An inline-style write sets neither: it cannot change what matches, only
    // what this element hands down. Then the inherited diff below decides, and a
    // paint-only write like `container.style.opacity = x` re-resolves exactly one
    // element instead of its entire subtree.
    const bool ownSelDirty = selectorForce | elem->takeSelectorDirty();
    // What this element alone matches may have moved (a class, its :hover);
    // false for an inline-style write. Its ::before / ::after re-match on it.
    const bool selfMatchDirty = elem->takeSelfMatchDirty();

    // The child list this element sits in, or its own, changed
    // (markStructureDirty). Its place among its siblings is a selector input
    // for it (:first-child, `.a + .b`), so it re-matches; what matches below
    // it can only change if it moved here from another parent, or its place
    // changed and some selector reads places in a qualifier
    // (`li:first-child .x`). A view put back where it was (the same parent,
    // index and siblings) re-matches only itself, and its subtree keeps its
    // matches: what is inside it is what it was. (A :has() reading the change
    // sits on this list's parent or above, never below a child.)
    bool placeReachesDown = false;
    if (place) {
        const Element::StyledPlace& was = elem->styledPlace();
        const bool moved = was.parentId != place->parentId;
        const bool replaced = was.index != place->index || was.siblingsHash != place->siblingsHash;
        // And the document-wide inputs (the sheets, the media, the root font
        // size): a subtree out of the document while one changed was styled
        // under the old one, all of it alike, which its root's key records.
        const auto& k = elem->styleShareKey();
        uint32_t rootFontBits = 0;
        std::memcpy(&rootFontBits, &rootFontSize_, sizeof(uint32_t));
        const bool staleInputs = !k || k->cascadeGeneration != cascade_.generation() ||
                                 k->mediaGeneration != mediaGeneration_ || k->rootFontSizeBits != rootFontBits;
        placeReachesDown = moved || staleInputs || (replaced && cascade_.positionReachesDescendants());
        elem->setStyledPlace(*place);
    }
    // Its own child list: it re-matches itself (:empty, :has()); a shadow
    // host's subtree re-matches as before.
    const bool childListChanged = elem->takeChildListDirty();
    const bool selDirty = ownSelDirty || place != nullptr || childListChanged;
    bool selDirtyDown = ownSelDirty || placeReachesDown || (childListChanged && elem->hasShadow());

    // A :hover flipped at or under this element's scope (set on the hovered
    // chains' common ancestor, so siblings are covered too). Unlike selDirty
    // this does NOT re-resolve the subtree: the only selector input that moved
    // is :hover, so an element can only re-match if some rule names :hover
    // outside its subject compound AND names this element as that subject
    // (`.row:hover .label` — hoverCanAffect). Everything else in the subtree
    // keeps the style it has, which is what keeps a mouse move off the bill of
    // whatever container it happens to be over.
    const bool hoverDirty = hoverForce | elem->takeHoverScopeDirty();
    const bool hoverResolve =
        hoverDirty && !selDirty &&
        cascade_.hoverCanAffect(elem->tagName(), elem->getAttribute("id"),
                                elem->getAttribute("class"));
    // Focus moved at or above this element (setActiveElement): the same
    // question, of the rules naming a focus pseudo-class in a qualifier.
    const bool focusDirty = focusForce | elem->takeFocusScopeDirty();
    const bool focusResolve =
        focusDirty && !selDirty &&
        cascade_.focusCanAffect(elem->tagName(), elem->getAttribute("id"), elem->getAttribute("class"));

    // An element with an active CSS animation or transition must re-resolve
    // its style every frame so applyOverrides() below re-runs and advances the
    // interpolated value — even when nothing marked it dirty. This is
    // deliberately decoupled from markDirty(): a compositor-promoted animation
    // (transform/opacity only) advances its style here without dirtying the
    // document, so the cached base is never re-recorded on its account. Without
    // this, applyOverrides only ran on the frame the animation was registered
    // and every animation froze on its first applied value.
    // (CSS animations and transitions are Web Animations records, so the web
    // manager answers for all three kinds.)
    bool animatingSelf = webAnimationManager_ && webAnimationManager_->hasActive(elem);

    bool needsResolve = force || selDirty || hoverResolve || focusResolve || elem->isDirty() ||
                        elem->computedStyle().empty() || animatingSelf;

    // Set below from the style diff: can this element's re-resolve have changed
    // anything a descendant sees? Only through an inherited value.
    bool passedDownChanged = false;
    // This element left display:none in this re-resolve, on a page with
    // @starting-style rules: its descendants re-resolve with it, each with no
    // before-change style (enteringRendering_).
    bool enteredRendering = false;
    const float prevRootFontSize = rootFontSize_;

    if (needsResolve) {
        perf_.elementsStyled++;
        auto* adapter = ElementRefAdapter::getOrCreate(elem);

        // Inline style: StyleProxy is the sole source (Element::setAttribute
        // routes "style" attribute writes into it too, see element.cpp), so
        // there's only one declaration block to resolve, not two to merge.
        const std::string& inlineText = elem->style().cssText();
        auto cascadeT0 = std::chrono::steady_clock::now();

        // The selector half of the cascade, always: what the element matches
        // is the one input that can change without anything on the element
        // itself changing (an ancestor's class, a sibling inserted before it).
        cascade_.matchRules(*adapter, parentStyle, /*startingStyle=*/false, matchScratch_);

        // Style sharing (dom/style_share.h). The rest of the inputs, the
        // attributes the style reads among them (presentation attributes,
        // table spans, and the <svg> size finishComputedStyle reads); not when
        // the sheet forces `inherit` onto a non-inherited property, which makes
        // every parent value an input.
        const std::string& tag = elem->tagName();
        const bool keyable = !forcedInherit_;
        StyleShareKey& key = keyScratch_;
        if (keyable) {
            cascade_.styleAttributes(*adapter, key.attributes, inlineText);
            if (sizedByAttributes(elem)) {
                for (const char* attr : {"width", "height"}) {
                    key.attributes += attr;
                    key.attributes += '=';
                    key.attributes += elem->getAttribute(attr);
                    key.attributes += '\0';
                }
            }
            key.cascadeGeneration = cascade_.generation();
            key.mediaGeneration = mediaGeneration_;
            static_assert(sizeof(float) == sizeof(uint32_t));
            std::memcpy(&key.rootFontSizeBits, &rootFontSize_, sizeof(uint32_t));
            key.parentToken = parentEl ? inheritTokenOf(parentEl) : 0;
            key.tag = tag;
            key.inlineStyle = inlineText;
            key.rules.assign(matchScratch_.begin(), matchScratch_.end());
            key.computeHash();
        }

        // Kept: the style the element has was resolved under these very
        // inputs and nothing has been laid over it since, so it is what a
        // resolve would produce. (Not while an ancestor just entered the
        // rendering — that resolve wants a starting style — and not with a
        // CSS animation named, which re-insertion has to restart.)
        const auto& oldKey = elem->styleShareKey();
        const bool topLayerMoved = (!topLayer_.empty() || !leavingTopLayer_.empty()) &&
                                   isInTopLayer(elem) != (elem->computedStyle().find("overlay") != elem->computedStyle().end());
        if (keyable && oldKey && *oldKey == key && enteringRendering_ == 0 && !animatingSelf && !topLayerMoved && !hasStyleOverlay(elem)) {
            auto an = elem->computedStyle().find("animation-name");
            if (an == elem->computedStyle().end() || an->second == "none") {
                perf_.cascadeMs += std::chrono::duration<double, std::milli>(
                                       std::chrono::steady_clock::now() - cascadeT0).count();
                perf_.stylesKept++;
                restyled_.push_back(elem);
                // Its style is what it was; its pseudos' rules can still match
                // differently if a selector input moved.
                if (force || selDirty || selfMatchDirty || hoverResolve || focusResolve || elem->pseudoAnimated())
                    pseudoRestyled_.push_back(elem);
                elem->clearDirty();
                goto children;
            }
        }

        // Shared: an element resolved earlier in this walk under equal inputs.
        std::shared_ptr<const StyleShareKey> sharedKey;
        const Element* donor = nullptr;
        if (keyable) {
            auto dit = styleDonors_.find(key.hash);
            if (dit != styleDonors_.end()) {
                for (const Element* d : dit->second) {
                    if (d->styleShareKey() && *d->styleShareKey() == key) { donor = d; break; }
                }
            }
            if (donor) sharedKey = donor->styleShareKey();
            else sharedKey = std::make_shared<const StyleShareKey>(key);
        }
        htmlayout::css::ComputedStyle computed =
            donor ? donor->computedStyle()
                  : cascade_.resolveMatched(*adapter, matchScratch_, inlineText, parentStyle);
        perf_.cascadeMs += std::chrono::duration<double, std::milli>(
                               std::chrono::steady_clock::now() - cascadeT0).count();
        if (donor) perf_.stylesShared++;
        else perf_.stylesResolved++;

        // The element has no before-change style when this is its first style,
        // or its first since it (or an ancestor) left display:none. Then its
        // transitions start from its starting style (CSS Transitions 2 §3.1):
        // the same cascade with the @starting-style rules matching too.
        std::optional<htmlayout::css::ComputedStyle> startingStyle;
        if (transitionManager_ && cascade_.usesStartingStyle() && !isDisplayNone(computed) &&
            (elem->computedStyle().empty() || isDisplayNone(elem->computedStyle()) ||
             enteringRendering_ > 0)) {
            startingStyle = cascade_.resolve(*adapter, inlineText, parentStyle,
                                             /*startingStyle=*/true);
            finishComputedStyle(elem, *startingStyle, parentStyle);
        }
        // A donor's style is already finished.
        if (!donor) finishComputedStyle(elem, computed, parentStyle);
        setOverlay(elem, computed);

        auto mgrT0 = std::chrono::steady_clock::now();
        // CSS transitions: detect property changes and start transitions
        if (transitionManager_ && startingStyle) {
            transitionManager_->onStyleChange(elem, *startingStyle, computed, transitionTime_);
        } else if (transitionManager_ && !elem->computedStyle().empty() &&
                   !(svgAnimations_ && svgAnimations_->animatesStyle(elem))) {   // (its value is no style change)
            transitionManager_->onStyleChange(elem, elem->computedStyle(), computed, transitionTime_);
        }

        // CSS animations: detect animation-name and start animations
        if (animationManager_) {
            animationManager_->onStyleChange(elem, computed, transitionTime_);
        }

        // Transitions and animations: CSS transitions, then CSS @keyframes
        // animations (in animation-name order), then script animations
        // (element.animate) — one Web Animations stack, one composite order.
        // Applied before the diff below, so an animated width relays out and
        // an animated colour reaches the children: the diff compares the
        // values this frame shows with the ones the last frame showed.
        // SVG's animations come under them all.
        if (svgAnimations_) svgAnimations_->applyStyle(elem, computed);
        if (webAnimationManager_) {
            webAnimationManager_->applyOverrides(elem, computed, transitionTime_);
            // A custom property on the move: what reads it is resolved with the
            // value it has now.
            if (const auto vars = webAnimationManager_->customValues(elem, computed); !vars.empty()) {
                std::string with;
                for (const auto& [name, value] : vars) with += name + ":" + value + " !important;";
                computed = cascade_.resolveMatched(*adapter, matchScratch_, inlineText + ";" + with, parentStyle);
                finishComputedStyle(elem, computed, parentStyle);
                setOverlay(elem, computed);
                if (svgAnimations_) svgAnimations_->applyStyle(elem, computed);
                webAnimationManager_->applyOverrides(elem, computed, transitionTime_);
                for (const auto& [name, value] : vars) computed[name] = value;
            }
        }

        // Did this re-resolve move any geometry? A hover that only repainted a
        // background didn't, and skips layout entirely; a change to width or
        // font-size did, and dirties this element's layout node (and, through
        // it, the ancestors that have to reflow around it) so the incremental
        // pass recomputes that chain and reuses every other subtree. Skipped
        // when the whole tree is already queued for relayout — the diff would
        // tell us nothing and every element would pay for it.
        // Both questions in one walk. When fullLayout_ is set the whole tree is
        // already relaying out, so the layout-affecting half is skipped (and can
        // never come back true).
        auto diffT0 = std::chrono::steady_clock::now();
        perf_.styleManagersMs += std::chrono::duration<double, std::milli>(diffT0 - mgrT0).count();
        StyleChange change = classifyStyleChange(elem->computedStyle(), computed,
                                                 /*wantLayout=*/!fullLayout_);
        perf_.styleDiffMs += std::chrono::duration<double, std::milli>(
                                 std::chrono::steady_clock::now() - diffT0).count();
        if (change.layoutAffecting) {
            layoutDirty_ = true;
            elem->markLayoutDirty();
        } else if (!fullLayout_ && !elem->computedStyle().empty() &&
                   hitTransformChanged(elem->computedStyle(), computed)) {
            // Laid out as it was, hit where it now shows: the pass only
            // recomputes this chain's hit bounds.
            layoutDirty_ = true;
            elem->markHitBoundsDirty();
        }

        // Nothing inherited moved ⇒ no descendant's computed style can differ,
        // so the recursion below stops here unless a descendant is dirty on its
        // own account.
        passedDownChanged = change.inherited;

        // Keep the custom-property set this element hands its children on the
        // same pointer when its contents did not change, so the descendants'
        // pointer comparison above stays quiet across an unrelated re-resolve.
        computed.stableChildVarsFrom(elem->computedStyle());
        // display:none flipping here takes the subtree out of (or back into)
        // the rendering without re-resolving it: the CSS animations and
        // transitions under it must hear of it in this same pass.
        const bool wasNone = isDisplayNone(elem->computedStyle());
        const bool displayFlipped = wasNone != isDisplayNone(computed);
        enteredRendering = displayFlipped && wasNone && cascade_.usesStartingStyle();
        // Can its ::before / ::after differ? Only through what they match (a
        // selector input), what they inherit (an inherited value or a custom
        // property), or a first style; a forced `inherit` reads anything.
        const bool firstStyle = elem->computedStyle().empty();
        const bool pseudoInputs = firstStyle || force || selDirty || selfMatchDirty || hoverResolve || focusResolve ||
                                  change.inherited || displayFlipped || !keyable || elem->pseudoAnimated() ||
                                  elem->computedStyle().varsForChildren() != computed.varsForChildren();
        if (pseudoInputs) pseudoRestyled_.push_back(elem);
        elem->setComputedStyle(std::move(computed));
        // The style is its key's exactly unless an animation or transition
        // laid a value over it (or holds one back): then it carries no key, so
        // it is neither kept next time nor copied into another element.
        if (sharedKey && !hasStyleOverlay(elem)) {
            if (!donor) styleDonors_[sharedKey->hash].push_back(elem);
            elem->setStyleShareKey(std::move(sharedKey));
        }
        if (displayFlipped) {
            if (transitionManager_) transitionManager_->displayToggled(elem);
            if (animationManager_) animationManager_->displayToggled(elem);
        }

        // ::before / ::after generated content is resolved in a separate pass
        // (resolveGeneratedContent) once all styles are known — counter() and
        // the quote keywords depend on scopes and nesting that only make sense
        // in tree order. Note this element for that pass (pseudoRestyled_
        // above, when its pseudos' inputs moved): its pseudo-elements are the
        // only ones that can have changed, since a pseudo's rules are matched
        // against its originating element and inherit from its style.
        restyled_.push_back(elem);

        elem->clearDirty();
        if (!parentStyle && rootFontSize_ != prevRootFontSize) selDirtyDown = true;
    }
children:

    // Recurse into children. They must re-resolve when a selector input changed
    // at or above this element (their rule set may differ) or when an inherited
    // value this element hands down actually changed. Otherwise they keep the
    // style they have — a child that is dirty on its own account still resolves,
    // the recursion always walks the tree.
    //
    // Unless the page forces `inherit` on a property that does not normally
    // inherit (`border: inherit`): that ties a descendant's value to a parent
    // property the inherited-value diff above never looks at, so give up the
    // scoping and re-resolve the subtree the way we always did.
    const bool childForce =
        needsResolve && (selDirtyDown || passedDownChanged || forcedInherit_ || enteredRendering);
    struct EnteringScope {
        int& depth;
        bool on;
        EnteringScope(int& d, bool o) : depth(d), on(o) { if (on) ++depth; }
        ~EnteringScope() { if (on) --depth; }
    } entering(enteringRendering_, enteredRendering);
    // The hover scope carries all the way down: `.row:hover .cell .label` names
    // a subject several levels below the element whose :hover flipped, and the
    // levels in between re-match nothing themselves.
    const bool childHoverForce = hoverDirty;
    const bool childFocusForce = focusDirty;

    // Nothing below this element is marked (Element::notePathDirty) and
    // nothing here reaches down: its subtree keeps its styles unvisited.
    std::vector<const Node*> marked;
    const bool fewMarked = elem->takeMarkedChildren(/*style=*/true, marked);
    const bool markedBelow = elem->takeStyleDescendantDirty();
    if (!markedBelow && !childForce && !selDirtyDown && !childHoverForce && !childFocusForce && !childListChanged)
        return;

    ShadowRoot* sr = elem->hasShadow() ? elem->shadowRoot() : nullptr;
    if (!sr) {
        if (!childListChanged) {
            // A few children of a long list, and nothing from here: those, in order.
            if (fewMarked && !childForce && !selDirtyDown && !childHoverForce && !childFocusForce) {
                const auto& kids = elem->childNodes();
                std::vector<size_t> at;
                for (const Node* n : marked) {
                    auto it = std::find(kids.begin(), kids.end(), n);
                    if (it != kids.end()) at.push_back(static_cast<size_t>(it - kids.begin()));
                }
                std::sort(at.begin(), at.end());
                for (size_t i : at)
                    if (i < kids.size() && kids[i]->nodeType() == NodeType::Element)
                        resolveStylesRecursive(static_cast<Element*>(kids[i]), elem, false, false, false, false);
                return;
            }
            for (auto* child : elem->childNodes()) {
                if (child->nodeType() == NodeType::Element) {
                    resolveStylesRecursive(static_cast<Element*>(child), elem,
                                           childForce, selDirtyDown, childHoverForce, childFocusForce);
                }
            }
            return;
        }
        // The child list changed: each child's place now (see above).
        Element::StyledPlace childPlace;
        childPlace.parentId = elem->nodeId();
        size_t h = 0x9e3779b97f4a7c15ull;
        for (auto* child : elem->childNodes())
            if (child->nodeType() == NodeType::Element)
                h ^= static_cast<size_t>(child->nodeId()) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        childPlace.siblingsHash = h;
        for (auto* child : elem->childNodes()) {
            if (child->nodeType() != NodeType::Element) continue;
            resolveStylesRecursive(static_cast<Element*>(child), elem, childForce, selDirtyDown,
                                   childHoverForce, childFocusForce, &childPlace);
            ++childPlace.index;
        }
        return;
    }

    // A shadow host: its shadow tree first, then its light children, which
    // inherit through the FLAT tree — a child assigned to a <slot> takes its
    // inherited values from that slot (so from whatever the shadow tree wraps
    // the slot in), not from the host. The slots have to be resolved before
    // the children that read them, and a slot that re-resolved this pass
    // forces the children assigned to it.
    const size_t restyledBefore = restyled_.size();
    for (auto* child : sr->childNodes()) {
        if (child->nodeType() == NodeType::Element) {
            resolveStylesRecursive(static_cast<Element*>(child), elem,
                                   childForce, selDirtyDown, childHoverForce, childFocusForce);
        }
    }
    std::unordered_set<const Element*> restyledSlots;
    for (size_t i = restyledBefore; i < restyled_.size(); ++i) {
        if (restyled_[i]->tagName() == "SLOT") restyledSlots.insert(restyled_[i]);
    }
    for (auto* child : elem->childNodes()) {
        if (child->nodeType() != NodeType::Element) continue;
        auto* childEl = static_cast<Element*>(child);
        Element* slot = sr->assignedSlot(childEl);
        Element* inheritFrom = slot ? slot : elem;
        const bool force = childForce || (slot && restyledSlots.count(slot) != 0);
        resolveStylesRecursive(childEl, inheritFrom, force, selDirtyDown, childHoverForce, childFocusForce);
    }
}

} // namespace bro::dom
