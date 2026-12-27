// CanvasScene's drawing state: the style setters and getters, font resolution
// and shaping, the paint each draw records with (globalAlpha, composite op,
// shadow and filter), and text placement, measurement and recording.

#include "canvas/canvas_scene.h"
#include "render/filter_chain.h"
#include "render/font_family.h"
#include <algorithm>
#include <cmath>
#include <span>

namespace bro::canvas {

// ---------------------------------------------------------------------------
// State setters
// ---------------------------------------------------------------------------

void CanvasScene::setFillColor(const gfx::Color& c) {
    state_.fillPaint.color = c;
    // Canvas 2D spec: assigning a solid color to fillStyle replaces any
    // gradient or pattern that was previously there.
    state_.fillGradient.reset();
    state_.fillPattern.reset();
}

static void bytesOf(const gfx::Color& c, uint8_t& r, uint8_t& g, uint8_t& b, uint8_t& a) {
    auto byte = [](float v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    r = byte(c.r); g = byte(c.g); b = byte(c.b); a = byte(c.a);
}

void CanvasScene::getFillColor(uint8_t& r, uint8_t& g, uint8_t& b, uint8_t& a) const {
    bytesOf(state_.fillPaint.color, r, g, b, a);
}

void CanvasScene::setStrokeColor(const gfx::Color& c) {
    state_.strokePaint.color = c;
    state_.strokeGradient.reset();
    state_.strokePattern.reset();
}

void CanvasScene::getStrokeColor(uint8_t& r, uint8_t& g, uint8_t& b, uint8_t& a) const {
    bytesOf(state_.strokePaint.color, r, g, b, a);
}

void CanvasScene::setFillGradient(std::shared_ptr<CanvasGradientData> gradient) {
    state_.fillGradient = std::move(gradient);
    state_.fillPattern.reset();
}

void CanvasScene::setStrokeGradient(std::shared_ptr<CanvasGradientData> gradient) {
    state_.strokeGradient = std::move(gradient);
    state_.strokePattern.reset();
}

void CanvasScene::setFillPattern(std::shared_ptr<CanvasPatternData> pattern) {
    state_.fillGradient.reset();
    state_.fillPattern = std::move(pattern);
}

void CanvasScene::setStrokePattern(std::shared_ptr<CanvasPatternData> pattern) {
    state_.strokeGradient.reset();
    state_.strokePattern = std::move(pattern);
}

void CanvasScene::setLineWidth(float w) {
    if (!std::isfinite(w) || w <= 0.0f) return;
    state_.lineWidthVal = w;
    state_.strokePaint.stroke->width = w;
}

float CanvasScene::lineWidth() const { return state_.lineWidthVal; }

void CanvasScene::setGlobalAlpha(float a) {
    if (!std::isfinite(a)) return;
    state_.globalAlphaVal = std::clamp(a, 0.0f, 1.0f);
}

float CanvasScene::globalAlpha() const { return state_.globalAlphaVal; }

void CanvasScene::setLineCap(int cap) {
    state_.lineCapVal = cap;
    if (cap >= 0 && cap <= 2) state_.strokePaint.stroke->cap = static_cast<gfx::Stroke::Cap>(cap);
}

int CanvasScene::lineCap() const { return state_.lineCapVal; }

void CanvasScene::setLineJoin(int join) {
    state_.lineJoinVal = join;
    if (join >= 0 && join <= 2) state_.strokePaint.stroke->join = static_cast<gfx::Stroke::Join>(join);
}

int CanvasScene::lineJoin() const { return state_.lineJoinVal; }

void CanvasScene::setMiterLimit(float limit) {
    if (!std::isfinite(limit) || limit <= 0.0f) return;
    state_.miterLimitVal = limit;
    state_.strokePaint.stroke->miterLimit = limit;
}

float CanvasScene::miterLimit() const { return state_.miterLimitVal; }

static gfx::Blend blendModeFromOp(int op) {
    switch (op) {
    case 0:  return gfx::Blend::SrcOver;
    case 1:  return gfx::Blend::SrcIn;
    case 2:  return gfx::Blend::SrcOut;
    case 3:  return gfx::Blend::SrcATop;
    case 4:  return gfx::Blend::DstOver;
    case 5:  return gfx::Blend::DstIn;
    case 6:  return gfx::Blend::DstOut;
    case 7:  return gfx::Blend::DstATop;
    case 8:  return gfx::Blend::Lighten;
    case 9:  return gfx::Blend::Darken;
    case 10: return gfx::Blend::Xor;
    case 11: return gfx::Blend::Plus;
    case 12: return gfx::Blend::Multiply;
    case 13: return gfx::Blend::Screen;
    case 14: return gfx::Blend::Overlay;
    case 15: return gfx::Blend::ColorDodge;
    case 16: return gfx::Blend::ColorBurn;
    case 17: return gfx::Blend::HardLight;
    case 18: return gfx::Blend::SoftLight;
    case 19: return gfx::Blend::Difference;
    case 20: return gfx::Blend::Exclusion;
    case 21: return gfx::Blend::Src;
    case 22: return gfx::Blend::Hue;
    case 23: return gfx::Blend::Saturation;
    case 24: return gfx::Blend::Color;
    case 25: return gfx::Blend::Luminosity;
    default: return gfx::Blend::SrcOver;
    }
}

void CanvasScene::setGlobalCompositeOperation(int op) {
    state_.compositeOp = op;
}

int CanvasScene::globalCompositeOperation() const { return state_.compositeOp; }

void CanvasScene::setFont(const std::string& fontStr) {
    state_.fontStr = fontStr;
    applyFont();
}

void CanvasScene::setTextAlign(int align) {
    state_.textAlignVal = align;
}

void CanvasScene::setTextBaseline(int bl) {
    state_.textBaselineVal = bl;
}

void CanvasScene::setDirection(int dir) {
    state_.directionVal = dir;
}

void CanvasScene::setShadowBlur(float blur) {
    if (std::isfinite(blur) && blur >= 0.0f) state_.shadowBlurVal = blur;
}

void CanvasScene::getShadowColor(uint8_t& r, uint8_t& g, uint8_t& b, uint8_t& a) const {
    bytesOf(state_.shadowColor, r, g, b, a);
}

void CanvasScene::setShadowOffsetX(float x) { if (std::isfinite(x)) state_.shadowOX = x; }
void CanvasScene::setShadowOffsetY(float y) { if (std::isfinite(y)) state_.shadowOY = y; }

void CanvasScene::setImageSmoothingEnabled(bool v) {
    state_.imgSmooth = v;
}

void CanvasScene::setImageSmoothingQuality(int q) {
    if (q >= 0 && q <= 2) state_.smoothQuality = q;
}

bool CanvasScene::setFilter(const std::string& filter, FilterColor currentColor,
                            FilterLengthContext lengths, const ReferencedFilter& referenced) {
    std::vector<render::CssFilterParams> list;
    std::vector<FilterReference> refs;
    // em in a filter is the context's font-size when the filter is set.
    lengths.fontSize = parseCSSFont(state_.fontStr).size;
    if (!parseCanvasFilter(filter, list, currentColor, lengths, &refs)) return false;
    state_.filterStr = filter;
    // "none" parses to an empty list, and an empty chain is a null filter, so
    // a filter that does nothing costs a draw nothing.
    const std::span<const render::CssFilterParams> all(list);
    gfx::FilterRef made;
    size_t done = 0;
    for (const FilterReference& ref : refs) {
        made = render::cssFilter(all.subspan(done, ref.at - done), std::move(made));
        done = ref.at;
        if (referenced && !ref.id.empty()) made = referenced(ref.id, std::move(made));
    }
    state_.filter = render::cssFilter(all.subspan(done), std::move(made));
    return true;
}

// ---------------------------------------------------------------------------
// Font management
// ---------------------------------------------------------------------------

void CanvasScene::refreshFont() {
    if (!renderer_ || renderer_->fontGeneration() == fontGeneration_) return;
    fontGeneration_ = renderer_->fontGeneration();
    fontCache_.clear();
    fallbackCache_.clear();
    shaper_.clear();
    applyFont();
}

void CanvasScene::setTextRendering(const std::string& v) {
    if (v != "auto" && v != "optimizeSpeed" && v != "optimizeLegibility" && v != "geometricPrecision") return;
    state_.textRendering = v;
    applyFont();
}

void CanvasScene::applyFont() {
    const std::string& fontStr = state_.fontStr;
    const bool geometric = state_.textRendering == "geometricPrecision";
    auto it = fontCache_.find(fontStr);
    if (it != fontCache_.end()) {
        font_ = it->second.font;
        if (geometric) font_.hint = gfx::Hint::None;
        fontFamily_ = it->second.family;
        fontStyle_ = it->second.style;
        return;
    }

    const auto pf = parseCSSFont(fontStr);
    const gfx::FontStyle style{pf.weight, pf.italic};
    // The page's faces, then the installed ones, as for all other text.
    const render::FontFaces faces = renderer_ ? renderer_->fontFaces() : nullptr;
    const gfx::Font font = render::resolveFont(pf.family, pf.size, style, faces.get());

    static constexpr size_t kMaxFontCache = 256;
    if (fontCache_.size() >= kMaxFontCache) fontCache_.clear();
    fontCache_[fontStr] = {font, pf.family, style};
    font_ = font;
    if (geometric) font_.hint = gfx::Hint::None;
    fontFamily_ = pf.family;
    fontStyle_ = style;
}

render::TextDirection CanvasScene::baseDirection() const {
    // `inherit` should take the canvas element's computed CSS direction. The
    // scene reaches its backing element only through opaque callbacks, so it
    // cannot read a computed style from here; `inherit` therefore behaves as
    // `ltr`, which is what it resolves to for any document that has not set
    // direction. Scripts that need RTL on a canvas set ctx.direction = "rtl"
    // explicitly, which is honoured exactly.
    return state_.directionVal == 1 ? render::TextDirection::RTL : render::TextDirection::LTR;
}

// A CSS length in px; em and ch are of the font.
static bool spacingPx(const std::string& length, float fontSize, float& px) {
    char* end = nullptr;
    const float v = std::strtof(length.c_str(), &end);
    if (end == length.c_str() || !std::isfinite(v)) return false;
    static constexpr struct { std::string_view name; float px; bool ofFont; } kUnits[] = {
        {"px", 1, false}, {"em", 1, true}, {"rem", 16, false}, {"pt", 96 / 72.0f, false}, {"pc", 16, false},
        {"in", 96, false}, {"cm", 96 / 2.54f, false}, {"mm", 96 / 25.4f, false}, {"ex", 0.5f, true}, {"ch", 0.5f, true}};
    for (const auto& unit : kUnits) {
        if (unit.name != end) continue;
        px = v * unit.px * (unit.ofFont ? fontSize : 1.0f);
        return true;
    }
    return false;
}

const render::ShapedRun* CanvasScene::shapeCurrent(std::string_view text) {
    if (text.empty()) return nullptr;
    return shaper_.shape(text, font_, fontFamily_, fontStyle_, fallbackCache_, baseDirection(),
                         render::TextShapingEngine::ligaturesFor(spacing().letter != 0, true),
                         state_.fontKerning == "none" ? "kern=0" : "");
}

void CanvasScene::setSpacing(std::string& to, const std::string& length) {
    float px;
    if (spacingPx(length, font_.size, px)) to = length;
}

render::Spacing CanvasScene::spacing() const {
    render::Spacing s;
    spacingPx(state_.letterSpacingStr, font_.size, s.letter);
    spacingPx(state_.wordSpacingStr, font_.size, s.word);
    return s;
}

// ---------------------------------------------------------------------------
// Paint helpers
// ---------------------------------------------------------------------------

bool CanvasScene::shadowActive() const {
    return state_.shadowColor.a > 0 &&
           (state_.shadowBlurVal > 0.0f || state_.shadowOX != 0.0f || state_.shadowOY != 0.0f);
}

bool CanvasScene::drawIsLayered() const {
    return state_.filter || shadowActive();
}

gfx::FilterRef CanvasScene::shadowFilter() const {
    if (!shadowActive()) return nullptr;
    const float sigma = state_.shadowBlurVal / 2.0f;
    auto f = std::make_shared<gfx::Filter>();
    f->kind = gfx::Filter::Kind::Shadow;
    f->p = {state_.shadowOX, state_.shadowOY, sigma, sigma};
    f->color = state_.shadowColor;
    f->only = true;
    // The filter's output is what the shadow is cast from; without one, the
    // draw itself.
    if (state_.filter) f->in = {state_.filter};
    return f;
}

float CanvasScene::drawAlpha() const {
    return drawIsLayered() ? 1.0f : state_.globalAlphaVal;
}

gfx::Blend CanvasScene::drawBlend() const {
    return drawIsLayered() ? gfx::Blend::SrcOver : blendModeFromOp(state_.compositeOp);
}

// imageSmoothingQuality follows what Chromium maps its three levels to:
// `low` is bilinear, `medium` adds mipmaps (so a large downscale averages
// rather than aliasing), `high` is a cubic resampler. With smoothing off the
// quality is irrelevant: nearest neighbour.
gfx::Sampling CanvasScene::imageSampling() const {
    using Filter = gfx::Sampling::Filter;
    if (!state_.imgSmooth) return {Filter::Nearest, false};
    switch (state_.smoothQuality) {
    case 2:  return {Filter::Cubic, false};
    case 1:  return {Filter::Linear, true};
    default: return {Filter::Linear, false};
    }
}

void CanvasScene::applyPattern(gfx::Paint& p, const std::shared_ptr<CanvasPatternData>& pat) const {
    if (!pat || !pat->image) return;
    p.shader = gfx::Shader::picture(pat->image, pat->tileX, pat->tileY, imageSampling(), pat->transform);
}

void CanvasScene::applyGradient(gfx::Paint& p, const std::shared_ptr<CanvasGradientData>& gradient) const {
    if (!gradient) return;
    p.shader = gradient->shader(format().plain());
    if (!p.shader) p.color = {0, 0, 0, 0};   // it paints transparent black
}

gfx::Paint CanvasScene::makeFillPaint() const {
    gfx::Paint p = state_.fillPaint;
    applyPattern(p, state_.fillPattern);
    applyGradient(p, state_.fillGradient);
    // A gradient or pattern has colors of its own, which only globalAlpha
    // changes: not the alpha of the fillStyle before it.
    p.color.a = (p.shader ? 1.0f : p.color.a) * drawAlpha();
    p.blend = drawBlend();
    return p;
}

gfx::Paint CanvasScene::makeImagePaint() const {
    gfx::Paint p;
    p.color.a = drawAlpha();
    p.blend = drawBlend();
    p.smooth = false;
    return p;
}

void CanvasScene::changed() {
    dirty_ = true;
    snapshotValid_ = false;
    snapshotPremulValid_ = false;
    snapshotImage_.reset();
}

void CanvasScene::recordDraw(CanvasCmd&& cmd) {
    if (drawIsLayered()) {
        cmd.filter = state_.filter;
        cmd.shadow = shadowFilter();
        cmd.layerAlpha = state_.globalAlphaVal;
        cmd.layerBlend = blendModeFromOp(state_.compositeOp);
    }
    commands_.push_back(std::move(cmd));
    changed();
}

gfx::Paint CanvasScene::makeStrokePaint() const {
    gfx::Paint p = state_.strokePaint;
    applyPattern(p, state_.strokePattern);
    applyGradient(p, state_.strokeGradient);
    p.color.a = (p.shader ? 1.0f : p.color.a) * drawAlpha();
    p.blend = drawBlend();
    float length = 0;
    for (float d : state_.lineDash) length += d;
    if (length > 0 && std::isfinite(length)) {
        p.stroke->dash = state_.lineDash;
        p.stroke->dashOffset = state_.lineDashOffset;
    }
    return p;
}

void CanvasScene::setLineDash(const std::vector<float>& segments) {
    // A negative or non-finite entry makes the whole call a no-op: the spec
    // returns before touching the dash list, so the previous dash survives.
    for (float v : segments) {
        if (!(v >= 0) || !std::isfinite(v)) return;
    }
    // A list of odd length is put twice, and reads back so.
    state_.lineDash = segments;
    if (segments.size() % 2 == 1) state_.lineDash.insert(state_.lineDash.end(), segments.begin(), segments.end());
}

const std::vector<float>& CanvasScene::lineDash() const { return state_.lineDash; }

void CanvasScene::setLineDashOffset(float off) {
    if (std::isfinite(off)) state_.lineDashOffset = off;
}

float CanvasScene::lineDashOffset() const { return state_.lineDashOffset; }

float CanvasScene::adjustTextX(float x, float textWidth) const {
    // `start` and `end` name the direction-relative edges: in RTL text the
    // start edge is the right one. `left` and `right` are absolute and do not
    // move. Getting this wrong is invisible in LTR, which is why the two pairs
    // were conflated before there was a direction to resolve them against.
    const bool rtl = baseDirection() == render::TextDirection::RTL;
    switch (state_.textAlignVal) {
    case 1: return x - textWidth / 2.0f;             // center
    case 2: return x - textWidth;                    // right
    case 0: return rtl ? x - textWidth : x;          // start
    case 3: return rtl ? x : x - textWidth;          // end
    default: return x;                                // left
    }
}

// The em box, normalized: the font's OS/2 typographic ascender and descender
// scaled so they sum to the font size.
//
// This is not the same as the ascent and descent of FontMetrics, which come from hhea
// and describe the font's LINE box — for Arial that is 0.905em of ascent, well
// above the em square. `top`, `middle` and `bottom` name the em box, not the
// line box, so using hhea for them put text about 4px off at 32px versus every
// browser. Chromium calls the same quantity the normalized typo ascent.
//
// Falls back to the hhea ratio when the face has no usable OS/2 table, which
// keeps a bitmap or synthesized face from collapsing to zero.
bool CanvasScene::typoMetrics(float& ascent, float& descent) const {
    const float size = font_.size;
    if (font_.face) {
        // OS/2: sTypoAscender is at byte 68, sTypoDescender at 70, both int16
        // in font design units. A table shorter than that is not version 0.
        constexpr uint32_t kOS2 = 'O' << 24 | 'S' << 16 | '/' << 8 | '2';
        const std::vector<uint8_t> os2 = font_.face->table(kOS2);
        if (os2.size() >= 72) {
            auto be16 = [&](size_t off) { return static_cast<int16_t>((os2[off] << 8) | os2[off + 1]); };
            const int asc = be16(68);
            const int desc = be16(70);   // negative below the baseline
            const float span = static_cast<float>(asc) - static_cast<float>(desc);
            if (span > 0.0f && asc > 0) {
                ascent = size * static_cast<float>(asc) / span;
                descent = size - ascent;
                return true;
            }
        }
    }
    const gfx::FontMetrics fm = font_.metrics();
    const float span = fm.descent - fm.ascent;
    if (span <= 0.0f) { ascent = size * 0.8f; descent = size * 0.2f; return false; }
    ascent = size * (-fm.ascent) / span;
    descent = size - ascent;
    return false;
}

float CanvasScene::adjustTextY(float y) const {
    float emAsc = 0.0f, emDesc = 0.0f;
    typoMetrics(emAsc, emDesc);
    switch (state_.textBaselineVal) {
    case 1: return y + emAsc;                              // top of the em box
    case 2: return y + emAsc - font_.size / 2.0f;     // middle of it
    case 3: return y - emDesc;                             // bottom of it
    case 4: return y - font_.metrics().ascent * 0.8f;    // hanging (approximation)
    case 5: return y - emDesc;                    // ideographic ≈ bottom
    default: return y;                             // alphabetic (baseline)
    }
}

// ---------------------------------------------------------------------------
// Text drawing
// ---------------------------------------------------------------------------

// fillText and strokeText differ only in which paint they build. Both shape
// here, on the JS thread, and record the resulting blob: replay then
// replays glyphs without shaping.
void CanvasScene::recordText(bool stroke, const std::string& text, float x, float y, float maxWidth) {
    if (text.empty()) return;
    refreshFont();
    std::string utf8Scratch;
    std::string_view t = render::ensureValidUtf8(text, utf8Scratch);

    CanvasCmd cmd;
    cmd.type = stroke ? CanvasCmd::kStrokeText : CanvasCmd::kFillText;
    cmd.paint = stroke ? makeStrokePaint() : makeFillPaint();

    const render::ShapedRun* run = shapeCurrent(t);
    if (!run) return;
    const float tw = run->width(spacing());
    cmd.blob = run->makeBlob(spacing());
    if (!cmd.blob) return;
    if (run->glyphCount() != t.size() ||
        std::any_of(t.begin(), t.end(), [](char c) { return static_cast<unsigned char>(c) >= 0x80; })) {
        cmd.text = t;
        cmd.clusters = run->clusterList(spacing());
    }

    if (maxWidth > 0.0f && tw > maxWidth) {
        cmd.p[0] = adjustTextX(0.0f, tw);
        cmd.p[1] = adjustTextY(y);
        cmd.p[2] = maxWidth / tw;
        cmd.p[3] = x;
    } else {
        cmd.p[0] = adjustTextX(x, tw);
        cmd.p[1] = adjustTextY(y);
        cmd.p[2] = 1.0f;
        cmd.p[3] = 0.0f;
    }
    recordDraw(std::move(cmd));
}

void CanvasScene::fillText(const std::string& text, float x, float y, float maxWidth) {
    recordText(/*stroke=*/false, text, x, y, maxWidth);
}

void CanvasScene::strokeText(const std::string& text, float x, float y, float maxWidth) {
    recordText(/*stroke=*/true, text, x, y, maxWidth);
}

CanvasTextMetrics CanvasScene::measureText(const std::string& text) {
    refreshFont();
    const gfx::FontMetrics fm = font_.metrics();
    std::string utf8Scratch;
    std::string_view t = render::ensureValidUtf8(text, utf8Scratch);

    CanvasTextMetrics m;
    gfx::Rect ink;
    if (const render::ShapedRun* run = shapeCurrent(t)) {
        m.width = run->width(spacing());
        ink = run->bounds();
        if (!ink.empty()) ink.right += m.width - run->width();
    }

    // Everything below is relative to the alignment point. `anchorX` is where
    // the text's left edge lands relative to it, and `baseOff` is where the
    // alphabetic baseline lands (positive = below). Both come from the very
    // functions fillText uses to place the text, so the reported box is
    // exactly the box that would be drawn.
    const float anchorX = adjustTextX(0.0f, m.width);
    const float baseOff = adjustTextY(0.0f);

    m.actualLeft  = -(ink.left + anchorX);
    m.actualRight = ink.right + anchorX;
    // The ink is y-down from the baseline: its top is negative for ink above it. Ascent is reported positive upward, hence the negation.
    m.actualAscent  = -(baseOff + ink.top);
    m.actualDescent = baseOff + ink.bottom;

    m.fontAscent  = -(baseOff + fm.ascent);
    m.fontDescent = baseOff + fm.descent;

    // The em square, from the face's OS/2 typographic metrics — the same
    // quantity `textBaseline: top` and `bottom` name, so these agree with
    // where the text would actually be placed.
    float emAsc = 0.0f, emDesc = 0.0f;
    typoMetrics(emAsc, emDesc);
    m.emAscent  = emAsc - baseOff;
    m.emDescent = emDesc + baseOff;

    m.alphabeticBaseline  = -baseOff;
    // No face here exposes a BASE table, so the hanging and ideographic
    // baselines use the conventional fractions of the ascent and descent that
    // browsers fall back to for fonts without one.
    m.hangingBaseline     = -baseOff + 0.8f * (-fm.ascent);
    m.ideographicBaseline = -baseOff - fm.descent;
    return m;
}

} // namespace bro::canvas
