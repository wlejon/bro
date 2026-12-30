// Fonts on macOS: CoreText, its glyphs drawn by CoreGraphics.

#include "gfx/font.h"

#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>

#include <dlfcn.h>

#include <array>
#include <cstring>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>

namespace bro::gfx {

namespace {

/// A CoreFoundation reference that is owned.
template <class T>
class Ref {
public:
    Ref() = default;
    explicit Ref(T made) : ref_(made) {}
    Ref(Ref&& o) noexcept : ref_(std::exchange(o.ref_, nullptr)) {}
    Ref& operator=(Ref&& o) noexcept {
        std::swap(ref_, o.ref_);
        return *this;
    }
    ~Ref() {
        if (ref_) CFRelease(ref_);
    }
    static Ref share(T held) {
        if (held) CFRetain(held);
        return Ref(held);
    }
    T get() const { return ref_; }
    explicit operator bool() const { return ref_ != nullptr; }

private:
    T ref_ = nullptr;
};

Ref<CFStringRef> cfString(const std::string& s) {
    return Ref(CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(s.data()), CFIndex(s.size()),
                                       kCFStringEncodingUTF8, false));
}

std::string utf8(CFStringRef s) {
    if (!s) return {};
    const CFRange all{0, CFStringGetLength(s)};
    CFIndex bytes = 0;
    CFStringGetBytes(s, all, kCFStringEncodingUTF8, 0, false, nullptr, 0, &bytes);
    std::string out(size_t(bytes), '\0');
    CFStringGetBytes(s, all, kCFStringEncodingUTF8, 0, false, reinterpret_cast<UInt8*>(out.data()), bytes, nullptr);
    return out;
}

Ref<CFMutableDictionaryRef> dictionary() {
    return Ref(CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
}
void set(const Ref<CFMutableDictionaryRef>& d, CFStringRef key, double value) {
    const Ref<CFNumberRef> n(CFNumberCreate(nullptr, kCFNumberDoubleType, &value));
    CFDictionarySetValue(d.get(), key, n.get());
}
std::optional<double> number(CFTypeRef v) {
    double out = 0;
    if (!v || CFGetTypeID(v) != CFNumberGetTypeID() ||
        !CFNumberGetValue(static_cast<CFNumberRef>(v), kCFNumberDoubleType, &out)) {
        return std::nullopt;
    }
    return out;
}

// ---- Weights ---------------------------------------------------------------------

// CoreText's weight, -1 to 1, for each hundred of CSS's.
const std::array<double, 11>& weights() {
    static const std::array<double, 11> all = [] {
        std::array<double, 11> w{-1, -0.80, -0.60, -0.40, 0, 0.23, 0.30, 0.40, 0.56, 0.62, 1};
        constexpr const char* names[] = {"UltraLight", "Thin",     "Light", "Regular", "Medium",
                                           "Semibold",   "Bold",     "Heavy", "Black"};
        std::array<double, 11> real = w;
        for (size_t k = 0; k < std::size(names); ++k) {
            // AppKit's own, where it is loaded.
            const void* at = dlsym(RTLD_DEFAULT, (std::string("NSFontWeight") + names[k]).c_str());
            if (!at) return w;
            real[k + 1] = *static_cast<const CGFloat*>(at);
        }
        return real;
    }();
    return all;
}

double weightOf(int css) {
    const auto& w = weights();
    if (css <= 0) return w.front();
    if (css >= 1000) return w.back();
    const size_t k = size_t(css / 100);
    return w[k] + (w[k + 1] - w[k]) * (css % 100) / 100.0;
}

int cssOf(double weight) {
    const auto& w = weights();
    for (size_t k = 0; k + 1 < w.size(); ++k) {
        if (weight >= w[k + 1]) continue;
        const double past = std::max(0.0, (weight - w[k]) / (w[k + 1] - w[k]));
        return int((double(k) + past) * 100 + 0.5);
    }
    return 1000;
}

FontStyle styleOf(CTFontRef font) {
    const Ref<CFDictionaryRef> traits(CTFontCopyTraits(font));
    if (!traits) return {};
    const double weight = number(CFDictionaryGetValue(traits.get(), kCTFontWeightTrait)).value_or(0);
    const double slant = number(CFDictionaryGetValue(traits.get(), kCTFontSlantTrait)).value_or(0);
    const double width = number(CFDictionaryGetValue(traits.get(), kCTFontWidthTrait)).value_or(0);
    return {cssOf(weight), slant != 0, float(100 + 100 * width)};
}

/// What to ask for. Without a family, the system's own.
Ref<CTFontDescriptorRef> descriptor(CFStringRef family, FontStyle style) {
    const auto attributes = dictionary(), traits = dictionary();
    set(traits, kCTFontWeightTrait, weightOf(style.weight));
    set(traits, kCTFontWidthTrait, std::max(-1.0, std::min((double(style.stretch) - 100) / 100, 1.0)));
    set(traits, kCTFontSlantTrait, style.italic ? 0.07 : 0);   // as much as CoreText takes for italic
    CFDictionarySetValue(attributes.get(), kCTFontTraitsAttribute, traits.get());
    if (family) CFDictionarySetValue(attributes.get(), kCTFontFamilyNameAttribute, family);
    return Ref(CTFontDescriptorCreateWithAttributes(attributes.get()));
}

/// Whether a family of that name is on this machine. To be asked before CoreText
/// matches a name: for one that macOS only has to download (Osaka, LiSong Pro)
/// matching waits for the service that would, without end where nobody can be
/// asked. A collection answers from what is installed.
bool installed(const std::string& family) {
    if (family.starts_with('.')) return true;   // the system's own, which no collection has
    static std::mutex& mutex = *new std::mutex;
    static auto& known = *new std::set<std::string>;   // that are; others may yet be installed
    {
        std::lock_guard lock(mutex);
        if (known.contains(family)) return true;
    }
    const Ref<CFStringRef> name = cfString(family);
    if (!name) return false;
    const auto attributes = dictionary();
    CFDictionarySetValue(attributes.get(), kCTFontFamilyNameAttribute, name.get());
    const Ref<CTFontDescriptorRef> like(CTFontDescriptorCreateWithAttributes(attributes.get()));
    const void* one[] = {like.get()};
    const Ref<CFArrayRef> asked(CFArrayCreate(nullptr, one, 1, &kCFTypeArrayCallBacks));
    const Ref<CTFontCollectionRef> collection(CTFontCollectionCreateWithFontDescriptors(asked.get(), nullptr));
    const Ref<CFArrayRef> found(collection ? CTFontCollectionCreateMatchingFontDescriptors(collection.get()) : nullptr);
    if (!found || CFArrayGetCount(found.get()) == 0) return false;
    std::lock_guard lock(mutex);
    known.insert(family);
    return true;
}

// ---- Drawing ---------------------------------------------------------------------

/// A bitmap to draw glyphs in, one for each thread and kind.
struct Bitmap {
    std::vector<uint32_t> pixels;
    int width = 0, height = 0;
    Ref<CGContextRef> context;

    /// Room for w by h at its lower left, cleared. Null when there is no memory.
    uint32_t* room(int w, int h, bool color) {
        if (!context || w > width || h > height) {
            auto grown = [](int have, int want) {
                while (have < want) have = have ? have * 2 : 64;
                return have;
            };
            width = grown(width, w), height = grown(height, h);
            context = {};
            pixels.assign(size_t(width) * size_t(height), 0);
            const Ref<CGColorSpaceRef> space(CGColorSpaceCreateDeviceRGB());
            const uint32_t alpha = color ? uint32_t(kCGImageAlphaPremultipliedFirst) : uint32_t(kCGImageAlphaNoneSkipFirst);
            context = Ref(CGBitmapContextCreate(pixels.data(), size_t(width), size_t(height), 8,
                                                size_t(width) * 4, space.get(), uint32_t(kCGBitmapByteOrder32Host) | alpha));
            if (!context) return nullptr;
            CGContextRef c = context.get();
            // Where a glyph goes is worked out before it comes here.
            CGContextSetAllowsFontSubpixelQuantization(c, false);
            CGContextSetShouldSubpixelQuantizeFonts(c, false);
            CGContextSetAllowsFontSubpixelPositioning(c, true);
            CGContextSetShouldSubpixelPositionFonts(c, true);
            CGContextSetTextDrawingMode(c, kCGTextFill);
            CGContextSetShouldAntialias(c, true);
            CGContextSetGrayFillColor(c, 0, 1);
            CGContextSetGrayStrokeColor(c, 0, 1);
        }
        uint32_t* at = pixels.data() + size_t(height - h) * size_t(width);
        for (int y = 0; y < h; ++y) std::fill_n(at + size_t(y) * size_t(width), w, color ? 0u : 0xFFFFFFFFu);
        return at;
    }
};

// Whether CoreGraphics draws smoothed glyphs differently, which the user may
// turn off: they are then a little heavier, and its coverage squared.
bool smooths() {
    static const bool does = [] {
        const Ref<CTFontRef> font(CTFontCreateWithName(CFSTR("Helvetica"), 16, nullptr));
        const UniChar c = 'S';
        CGGlyph glyph = 0;
        if (!font || !CTFontGetGlyphsForCharacters(font.get(), &c, &glyph, 1)) return false;
        std::vector<uint32_t> drawn[2];
        for (int k = 0; k < 2; ++k) {
            Bitmap b;
            if (!b.room(24, 24, false)) return false;
            CGContextSetShouldSmoothFonts(b.context.get(), k == 1);
            const CGPoint at{4, 4};
            CTFontDrawGlyphs(font.get(), &glyph, &at, 1, b.context.get());
            CGContextFlush(b.context.get());
            drawn[k] = b.pixels;
        }
        return drawn[0] != drawn[1];
    }();
    return does;
}

// ---- Faces -----------------------------------------------------------------------

/// The same face at a size, with the spacing and the design of its own.
Ref<CTFontRef> sized(CTFontRef font, double size) {
    // Neither has a public name. The first keeps a system font from becoming
    // another, with other glyphs, as it grows; the second leaves its tracking out.
    const CFStringRef optical = CFSTR("NSCTFontOpticalSizeAttribute"), tracking = CFSTR("NSCTFontUnscaledTrackingAttribute");
    const Ref<CFTypeRef> own(CTFontCopyAttribute(font, optical));
    const double designed = number(own.get()).value_or(0);
    const auto attributes = dictionary();
    set(attributes, optical, designed > 0 ? designed : CTFontGetSize(font));
    const int zero = 0;
    const Ref<CFNumberRef> none(CFNumberCreate(nullptr, kCFNumberIntType, &zero));
    CFDictionarySetValue(attributes.get(), tracking, none.get());
    const Ref<CTFontDescriptorRef> d(CTFontDescriptorCreateWithAttributes(attributes.get()));
    return Ref(CTFontCreateCopyWithAttributes(font, size, nullptr, d.get()));
}

uint16_t big(const std::vector<uint8_t>& t, size_t at) { return at + 2 <= t.size() ? uint16_t(t[at] << 8 | t[at + 1]) : 0; }

constexpr uint32_t tagOf(const char (&s)[5]) {
    return uint32_t(uint8_t(s[0])) << 24 | uint32_t(uint8_t(s[1])) << 16 | uint32_t(uint8_t(s[2])) << 8 | uint32_t(uint8_t(s[3]));
}

bool isEmpty(const CGRect& r) { return !(r.size.width > 0 && r.size.height > 0); }

class CoreTextFace final : public Face {
public:
    /// `own`: its style as its file says it, for one that is not installed.
    CoreTextFace(Ref<CTFontRef> font, bool own) : font_(std::move(font)) {
        family_ = utf8(Ref(CTFontCopyFamilyName(font_.get())).get());
        style_ = styleOf(font_.get());
        unitsPerEm_ = int(CTFontGetUnitsPerEm(font_.get()));
        pictures_ = !table(tagOf("sbix")).empty();
        os2_ = table(tagOf("OS/2"));
        if (const int w = big(os2_, 4); own && w > 0) style_.weight = std::min(w <= 10 ? w * 100 : w, 1000);
    }

    CTFontRef font() const { return font_.get(); }

    uint16_t glyph(char32_t c) const override {
        UniChar text[2];
        CGGlyph out[2] = {0, 0};
        CTFontGetGlyphsForCharacters(font_.get(), text, out, utf16(c, text));
        return out[0];
    }

    std::vector<uint8_t> table(uint32_t tag) const override {
        Ref<CFDataRef> data(CTFontCopyTable(font_.get(), tag, kCTFontTableOptionNoOptions));
        if (!data) {
            const Ref<CGFontRef> cg(CTFontCopyGraphicsFont(font_.get(), nullptr));
            if (cg) data = Ref(CGFontCopyTableForTag(cg.get(), tag));
        }
        if (!data) return {};
        const UInt8* at = CFDataGetBytePtr(data.get());
        return {at, at + CFDataGetLength(data.get())};
    }

    std::vector<std::pair<uint32_t, float>> axes() const override {
        std::call_once(axesOnce_, [this] {
            const Ref<CFArrayRef> list(CTFontCopyVariationAxes(font_.get()));
            if (!list) return;
            const Ref<CFDictionaryRef> moved(CTFontCopyVariation(font_.get()));   // those not at their default
            for (CFIndex k = 0, n = CFArrayGetCount(list.get()); k < n; ++k) {
                const auto axis = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(list.get(), k));
                const void* tag = CFDictionaryGetValue(axis, kCTFontVariationAxisIdentifierKey);
                const auto id = number(tag);
                auto value = moved && tag ? number(CFDictionaryGetValue(moved.get(), tag)) : std::nullopt;
                if (!value) value = number(CFDictionaryGetValue(axis, kCTFontVariationAxisDefaultValueKey));
                if (id && value) axes_.emplace_back(uint32_t(*id), float(*value));
            }
        });
        return axes_;
    }

    FaceRef varied(std::span<const std::pair<uint32_t, float>> wanted) const override {
        std::vector<std::pair<uint32_t, float>> all = axes();
        if (all.empty()) return nullptr;
        FontStyle style = style_;
        const Ref<CFArrayRef> list(CTFontCopyVariationAxes(font_.get()));
        const auto values = dictionary();
        for (CFIndex k = 0, n = list ? CFArrayGetCount(list.get()) : 0; k < n; ++k) {
            const auto axis = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(list.get(), k));
            const void* tag = CFDictionaryGetValue(axis, kCTFontVariationAxisIdentifierKey);
            const auto id = number(tag);
            if (!id) continue;
            const double low = number(CFDictionaryGetValue(axis, kCTFontVariationAxisMinimumValueKey)).value_or(-1e6);
            const double high = number(CFDictionaryGetValue(axis, kCTFontVariationAxisMaximumValueKey)).value_or(1e6);
            for (auto& [has, value] : all) {
                if (has != uint32_t(*id)) continue;
                for (const auto& [asked, to] : wanted) {
                    if (asked == has) value = float(std::max(low, std::min(double(to), high)));
                }
                if (has == tagOf("wght")) style.weight = int(value + 0.5f);
                if (has == tagOf("wdth")) style.stretch = value;
                const double v = value;
                const Ref<CFNumberRef> boxed(CFNumberCreate(nullptr, kCFNumberDoubleType, &v));
                CFDictionarySetValue(values.get(), tag, boxed.get());
            }
        }
        const auto attributes = dictionary();
        CFDictionarySetValue(attributes.get(), kCTFontVariationAttribute, values.get());
        const Ref<CTFontDescriptorRef> d(CTFontDescriptorCreateWithAttributes(attributes.get()));
        Ref<CTFontRef> made(CTFontCreateCopyWithAttributes(font_.get(), 0, nullptr, d.get()));
        if (!made) return nullptr;
        auto face = std::make_shared<CoreTextFace>(std::move(made), true);
        face->style_ = style;
        return face;
    }

    FontMetrics metrics(float size, Hint) const override {
        const Ref<CTFontRef> f = at(size);
        if (!f) return {};
        const CGRect box = CTFontGetBoundingBox(f.get());
        FontMetrics m;
        m.ascent = -float(CTFontGetAscent(f.get())), m.descent = float(CTFontGetDescent(f.get()));
        m.leading = float(CTFontGetLeading(f.get()));
        m.top = -float(CGRectGetMaxY(box)), m.bottom = -float(CGRectGetMinY(box));
        m.xHeight = float(CTFontGetXHeight(f.get())), m.capHeight = float(CTFontGetCapHeight(f.get()));
        m.underline = -float(CTFontGetUnderlinePosition(f.get()));
        m.underlineThickness = float(CTFontGetUnderlineThickness(f.get()));
        // CoreText has no strikeout, and makes up the heights of a font from
        // memory; the font says them itself.
        const float k = size / float(unitsPerEm_);
        auto said = [&](size_t at, size_t needs, float& out, float sign) {
            const int v = big(os2_, at);
            if (os2_.size() >= needs && v > 0 && v < 2 * unitsPerEm_) out = sign * k * float(v);
        };
        said(26, 78, m.strikeoutThickness, 1), said(28, 78, m.strikeout, -1);
        said(86, 96, m.xHeight, 1), said(88, 96, m.capHeight, 1);
        return m;
    }

    float advance(uint16_t g, float size, Hint) const override {
        const Ref<CTFontRef> f = at(size);
        CGSize out{};
        if (f) CTFontGetAdvancesForGlyphs(f.get(), kCTFontOrientationHorizontal, &g, &out, 1);
        return float(out.width);
    }

    Path outline(uint16_t g, float size, Hint) const override {
        const Ref<CTFontRef> f = at(size);
        const Ref<CGPathRef> drawn(f ? CTFontCreatePathForGlyph(f.get(), g, nullptr) : nullptr);
        Path out;
        if (!drawn) return out;
        CGPathApply(drawn.get(), &out, [](void* to, const CGPathElement* e) {
            Path& path = *static_cast<Path*>(to);
            const auto p = [e](int k) { return Point{float(e->points[k].x), -float(e->points[k].y)}; };
            switch (e->type) {
                case kCGPathElementMoveToPoint: path.moveTo(p(0).x, p(0).y); break;
                case kCGPathElementAddLineToPoint: path.lineTo(p(0).x, p(0).y); break;
                case kCGPathElementAddQuadCurveToPoint: path.quadTo(p(0), p(1)); break;
                case kCGPathElementAddCurveToPoint: path.cubicTo(p(0), p(1), p(2)); break;
                case kCGPathElementCloseSubpath: path.close(); break;
            }
        });
        return out;
    }

    // Apple's emoji are pictures in a format of its own.
    bool drawsColor(uint16_t g) const override { return pictures_ && !hasOutline(font_.get(), g); }

    bool mask(uint16_t g, float size, const Matrix& m, Point origin, Hint hint, GlyphMask& out) const override {
        return widerMask(g, size, 0, m, origin, hint, out);
    }

    bool widerMask(uint16_t g, float size, float wider, const Matrix& m, Point origin, Hint hint, GlyphMask& out) const override {
        const Ref<CTFontRef> f = at(size);
        if (!f || m.determinant() == 0) return false;
        const bool color = drawsColor(g);
        if (!color && !hasOutline(f.get(), g)) return false;
        // CoreGraphics has y up.
        const CGAffineTransform to = CGAffineTransformMake(m.a, -m.b, -m.c, m.d, 0, 0);
        CGRect box{};
        CTFontGetBoundingRectsForGlyphs(f.get(), kCTFontOrientationHorizontal, &g, &box, 1);
        box = CGRectApplyAffineTransform(box, to);
        if (isEmpty(box)) return false;
        const double line = wider * std::sqrt(std::fabs(m.determinant()));
        box = CGRectInset(box, -2 * line, -2 * line);   // the points of its corners included
        // A pixel more all round, for what smoothing adds.
        const double left = std::floor(box.origin.x) - 1, top = std::floor(-CGRectGetMaxY(box)) - 1;
        const double right = std::ceil(CGRectGetMaxX(box) + origin.x) + 1, bottom = std::ceil(-box.origin.y + origin.y) + 1;
        if (!(right - left <= 4096 && bottom - top <= 4096 && std::fabs(left) < 1e6 && std::fabs(top) < 1e6)) return false;
        const IRect bounds{int(left), int(top), int(right), int(bottom)};
        const int w = bounds.width(), h = bounds.height();

        thread_local Bitmap bitmaps[2];
        Bitmap& bitmap = bitmaps[color];
        const uint32_t* from = bitmap.room(w, h, color);
        if (!from) return false;
        CGContextRef c = bitmap.context.get();
        const bool smooth = !color && hint != Hint::None && smooths();
        CGContextSetShouldSmoothFonts(c, smooth);
        CGContextSetTextDrawingMode(c, line > 0 ? kCGTextFillStroke : kCGTextFill);
        CGContextSetLineWidth(c, line);
        CGContextSetMiterLimit(c, 4);
        CGContextSetTextMatrix(c, to);
        const CGPoint at = CGPointApplyAffineTransform(CGPointMake(origin.x - bounds.left, bounds.bottom - origin.y),
                                                       CGAffineTransformInvert(to));
        CTFontDrawGlyphs(f.get(), &g, &at, 1, c);
        CGContextFlush(c);

        out.color = color;
        out.bounds = bounds;
        out.pixels.resize(size_t(w) * size_t(h) * (color ? 4 : 1));
        uint8_t* into = out.pixels.data();
        for (int y = 0; y < h; ++y, from += bitmap.width) {
            for (int x = 0; x < w; ++x) {
                uint32_t r = from[x] >> 16 & 255, green = from[x] >> 8 & 255, b = from[x] & 255;
                if (color) {
                    *into++ = uint8_t(r), *into++ = uint8_t(green), *into++ = uint8_t(b), *into++ = uint8_t(from[x] >> 24);
                    continue;
                }
                // Black on white. Smoothed, it is the square root of what is left white.
                if (smooth) {
                    for (uint32_t* v : {&r, &green, &b}) *v = (*v * *v + 128) / 255;
                }
                *into++ = uint8_t(((255 - r) * 54 + (255 - green) * 183 + (255 - b) * 19) >> 8);
            }
        }
        return true;
    }

    static CFIndex utf16(char32_t c, UniChar out[2]) {
        if (c < 0x10000) {
            out[0] = UniChar(c);
            return 1;
        }
        out[0] = UniChar(0xD800 + ((c - 0x10000) >> 10)), out[1] = UniChar(0xDC00 + ((c - 0x10000) & 0x3FF));
        return 2;
    }

private:
    static bool hasOutline(CTFontRef f, CGGlyph g) {
        const Ref<CGPathRef> p(CTFontCreatePathForGlyph(f, g, nullptr));
        return p && !CGPathIsEmpty(p.get());
    }

    // The sizes last asked for: making one takes far longer than using it.
    Ref<CTFontRef> at(float size) const {
        if (!(size > 0)) return {};
        std::lock_guard lock(mutex_);
        for (size_t k = 0; k < sizes_.size(); ++k) {
            if (sizes_[k].first != size) continue;
            if (k) std::swap(sizes_[k], sizes_[k - 1]);
            return Ref<CTFontRef>::share(sizes_[k ? k - 1 : 0].second.get());
        }
        Ref<CTFontRef> made = sized(font_.get(), size);
        if (!made) return {};
        if (sizes_.size() >= 24) sizes_.pop_back();
        sizes_.emplace_back(size, Ref<CTFontRef>::share(made.get()));
        return made;
    }

    Ref<CTFontRef> font_;
    std::vector<uint8_t> os2_;
    bool pictures_ = false;
    mutable std::once_flag axesOnce_;
    mutable std::vector<std::pair<uint32_t, float>> axes_;
    mutable std::mutex mutex_;
    mutable std::vector<std::pair<float, Ref<CTFontRef>>> sizes_;
};

/// One Face for each of the system's.
FaceRef faceOf(Ref<CTFontRef> font) {
    static std::mutex& mutex = *new std::mutex;
    static auto& faces = *new std::vector<std::shared_ptr<const CoreTextFace>>;   // used until the process ends
    if (!font) return nullptr;
    std::lock_guard lock(mutex);
    for (const auto& f : faces) {
        if (CFEqual(f->font(), font.get())) return f;
    }
    faces.push_back(std::make_shared<CoreTextFace>(std::move(font), false));
    return faces.back();
}

bool has(CTFontRef font, char32_t c) {
    UniChar text[2];
    CGGlyph out[2] = {0, 0};
    return CTFontGetGlyphsForCharacters(font, text, out, CoreTextFace::utf16(c, text));
}

} // namespace

bool systemSmoothsGlyphs() { return smooths(); }

FaceRef matchFamily(const std::string& family, FontStyle style) {
    const Ref<CFStringRef> name = cfString(family);
    if (!name || !installed(family)) return nullptr;
    // One of that family, or none: CoreText would sooner give another.
    const void* must[] = {kCTFontFamilyNameAttribute};
    const Ref<CFSetRef> required(CFSetCreate(nullptr, must, 1, &kCFTypeSetCallBacks));
    const auto match = [&](FontStyle s) -> FaceRef {
        const Ref<CTFontDescriptorRef> found(
            CTFontDescriptorCreateMatchingFontDescriptor(descriptor(name.get(), s).get(), required.get()));
        return found ? faceOf(Ref(CTFontCreateWithFontDescriptor(found.get(), 0, nullptr))) : nullptr;
    };
    const FaceRef nearest = match(style);
    // CoreText takes the nearest weight; CSS, past 500, a heavier one before a
    // lighter: the bold of a family without a semibold.
    if (!nearest || style.weight <= 500 || nearest->style().weight >= style.weight) return nearest;
    for (int weight = (style.weight / 100 + 1) * 100; weight <= 900; weight += 100) {
        FontStyle heavier = style;
        heavier.weight = weight;
        const FaceRef face = match(heavier);
        if (face && face->style().weight >= style.weight && face->style().stretch == nearest->style().stretch &&
            face->style().italic == nearest->style().italic) {
            return face;
        }
    }
    return nearest;
}

FaceRef matchDefault(FontStyle style) {
    return faceOf(Ref(CTFontCreateWithFontDescriptor(descriptor(nullptr, style).get(), 0, nullptr)));
}

FaceRef matchCharacter(const std::string& family, FontStyle style, char32_t c, const std::string& language) {
    if (c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) return nullptr;
    const Ref<CFStringRef> name = family.empty() || !installed(family) ? Ref<CFStringRef>() : cfString(family);
    const Ref<CTFontRef> like(CTFontCreateWithFontDescriptor(descriptor(name.get(), style).get(), 0, nullptr));
    UniChar text[2];
    const CFIndex length = CoreTextFace::utf16(c, text);
    const Ref<CFStringRef> string(CFStringCreateWithCharacters(nullptr, text, length));
    const Ref<CFStringRef> spoken(cfString(language));
    if (!like || !string || !spoken) return nullptr;
    Ref<CTFontRef> found(CTFontCreateForStringWithLanguage(like.get(), string.get(), {0, length}, spoken.get()));
    if (!found || !has(found.get(), c)) return nullptr;
    const Ref<CFStringRef> itsFamily(CTFontCopyFamilyName(found.get()));
    const std::string named = utf8(itsFamily.get());
    // This has a box for every character there is, which is to have none.
    if (named == "LastResort" || named == ".LastResort") return nullptr;
    // Its family may have a face nearer to the style asked for.
    if (!named.empty() && named[0] != '.') {
        Ref<CTFontRef> styled(CTFontCreateWithFontDescriptor(descriptor(itsFamily.get(), style).get(), 0, nullptr));
        if (styled && has(styled.get(), c)) found = std::move(styled);
    }
    return faceOf(std::move(found));
}

FaceRef loadFace(std::shared_ptr<const void> keep, const void* data, size_t size) {
    if (!data || size == 0) return nullptr;
    // The bytes are the caller's, held for as long as CoreText has a use for them.
    auto* held = new std::shared_ptr<const void>(std::move(keep));
    CFAllocatorContext context{};
    context.info = held;
    context.deallocate = [](void*, void* info) { delete static_cast<std::shared_ptr<const void>*>(info); };
    const Ref<CFAllocatorRef> release(CFAllocatorCreate(nullptr, &context));
    const Ref<CFDataRef> bytes(
        CFDataCreateWithBytesNoCopy(nullptr, static_cast<const UInt8*>(data), CFIndex(size), release.get()));
    if (!bytes) return nullptr;
    const Ref<CTFontDescriptorRef> d(CTFontManagerCreateFontDescriptorFromData(bytes.get()));
    Ref<CTFontRef> font(d ? CTFontCreateWithFontDescriptor(d.get(), 0, nullptr) : nullptr);
    return font ? std::make_shared<CoreTextFace>(std::move(font), true) : nullptr;
}

std::vector<std::string> fontFamilies() {
    std::vector<std::string> out;
    const Ref<CFArrayRef> names(CTFontManagerCopyAvailableFontFamilyNames());
    for (CFIndex k = 0, n = names ? CFArrayGetCount(names.get()) : 0; k < n; ++k) {
        out.push_back(utf8(static_cast<CFStringRef>(CFArrayGetValueAtIndex(names.get(), k))));
    }
    return out;
}

} // namespace bro::gfx
