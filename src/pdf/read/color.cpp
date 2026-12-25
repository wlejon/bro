#include "pdf/read/color.h"

#include <algorithm>
#include <cmath>

namespace bro::pdf::read {

namespace {

float unit(float v) { return v > 0 ? std::min(v, 1.0f) : 0.0f; }

float encoded(float v) {   // to sRGB's curve
    v = unit(v);
    return v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f;
}

/// XYZ seen under `white` to sRGB, whose white is D65.
gfx::Color fromXyz(float x, float y, float z, const std::array<float, 3>& white) {
    x *= 0.9505f / white[0];
    y /= white[1];
    z *= 1.089f / white[2];
    return {encoded(3.2406f * x - 1.5372f * y - 0.4986f * z), encoded(-0.9689f * x + 1.8758f * y + 0.0415f * z),
            encoded(0.0557f * x - 0.2040f * y + 1.0570f * z), 1};
}

template <size_t N>
void read(Document& doc, const Object& o, std::array<float, N>& to) {
    const std::vector<double> v = doc.numbers(o);
    if (v.size() < N) return;
    for (size_t i = 0; i < N; ++i) to[i] = static_cast<float>(v[i]);
}

} // namespace

ColorSpaceRef ColorSpace::device(Kind kind) {
    static const auto make = [](Kind k, int n) {
        auto s = std::make_shared<ColorSpace>();
        s->kind = k;
        s->components = n;
        return ColorSpaceRef(std::move(s));
    };
    static const ColorSpaceRef gray = make(Kind::Gray, 1), rgb = make(Kind::Rgb, 3), cmyk = make(Kind::Cmyk, 4), pattern = make(Kind::Pattern, 0);
    return kind == Kind::Rgb ? rgb : kind == Kind::Cmyk ? cmyk : kind == Kind::Pattern ? pattern : gray;
}

namespace {

std::shared_ptr<const IccProfile> profileOf(Document& doc, const Object& raw, int components) {
    const int num = raw.ref().num;
    if (const auto it = doc.profiles.find(num); num && it != doc.profiles.end()) return it->second;
    std::shared_ptr<const IccProfile> made = IccProfile::load(doc.bytes(doc.resolve(raw)), components);
    if (!num) return made;
    if (doc.profiles.size() >= 64) doc.profiles.clear();
    doc.profiles[num] = made;
    return made;
}

} // namespace

ColorSpaceRef ColorSpace::device(Document& doc, Kind kind, const Object& resources, int depth) {
    const int n = kind == Kind::Cmyk ? 4 : kind == Kind::Rgb ? 3 : 1;
    const Object named = doc.at(resources, "ColorSpace");
    if (const Object& own = named.dict()[n == 4 ? "DefaultCMYK" : n == 3 ? "DefaultRGB" : "DefaultGray"]; !own.isNull())
        if (const ColorSpaceRef s = load(doc, own, Object(), depth + 1); s && s->components == n && s->kind != Kind::Pattern && s->kind != Kind::Indexed) return s;
    if (kind != Kind::Cmyk) return device(kind);
    if (doc.inks) return doc.inks;
    doc.inks = device(kind);
    const Object intents = doc.at(doc.catalog(), "OutputIntents");
    for (const Object& i : intents.items()) {
        const Object intent = doc.resolve(i);
        const Object& profile = intent.dict()["DestOutputProfile"];
        if (profile.isNull()) continue;
        const auto p = profileOf(doc, profile, 4);
        if (!p) continue;
        auto s = std::make_shared<ColorSpace>(*device(kind));
        s->profile_ = p;
        doc.inks = s;
        break;
    }
    return doc.inks;
}

ColorSpaceRef ColorSpace::load(Document& doc, const Object& object, const Object& resources, int depth) {
    if (depth > 8) return nullptr;
    const Object o = doc.resolve(object);
    if (o.isName()) {
        const std::string& n = o.text();
        if (n == "DeviceGray" || n == "G" || n == "CalGray") return device(doc, Kind::Gray, resources, depth);
        if (n == "DeviceRGB" || n == "RGB" || n == "CalRGB") return device(doc, Kind::Rgb, resources, depth);
        if (n == "DeviceCMYK" || n == "CMYK") return device(doc, Kind::Cmyk, resources, depth);
        if (n == "Pattern") return device(Kind::Pattern);
        const Object named = doc.at(doc.at(resources, "ColorSpace"), n);
        return named.isNull() ? nullptr : load(doc, named, Object(), depth + 1);
    }
    const std::vector<Object>& a = o.items();
    if (a.empty()) return nullptr;
    const std::string kind = doc.resolve(a[0]).text();
    const auto item = [&](size_t i) { return i < a.size() ? doc.resolve(a[i]) : Object(); };
    if (a.size() == 1) return load(doc, Object::ofText(Object::Kind::Name, kind), resources, depth + 1);
    auto s = std::make_shared<ColorSpace>();
    if (kind == "ICCBased") {
        const Object profile = item(1);
        const int n = doc.at(profile, "N").integer();
        if (const auto p = n > 0 && n <= 15 ? profileOf(doc, a[1], n) : nullptr) {
            if (p->isSrgb()) return device(Kind::Rgb);
            s->kind = Kind::Icc;
            s->components = n;
            s->profile_ = p;
            if (p->isLab()) read(doc, profile.dict()["Range"], s->labRange_);
            return s;
        }
        if (profile.dict().has("Alternate")) {
            const ColorSpaceRef other = load(doc, profile.dict()["Alternate"], resources, depth + 1);
            if (other && other->kind != Kind::Pattern && (other->components == n || !n)) return other;
        }
        return n == 1 ? device(Kind::Gray) : n == 4 ? device(doc, Kind::Cmyk, Object(), depth + 1) : n == 3 ? device(Kind::Rgb) : nullptr;
    }
    if (kind == "CalGray" || kind == "CalRGB" || kind == "Lab") {
        const Object d = item(1);
        s->kind = kind == "Lab" ? Kind::Lab : kind == "CalRGB" ? Kind::CalRgb : Kind::CalGray;
        s->components = s->kind == Kind::CalGray ? 1 : 3;
        read(doc, d.dict()["WhitePoint"], s->white_);
        for (float& w : s->white_) if (!(w > 0.01f)) w = 1;
        if (s->kind == Kind::CalGray) s->gamma_[0] = static_cast<float>(doc.at(d, "Gamma").number(1));
        else read(doc, d.dict()["Gamma"], s->gamma_);
        read(doc, d.dict()["Matrix"], s->matrix_);
        read(doc, d.dict()["Range"], s->range_);
        return s;
    }
    if (kind == "Indexed" || kind == "I") {
        s->kind = Kind::Indexed;
        s->base = load(doc, item(1), resources, depth + 1);
        if (!s->base || s->base->kind == Kind::Pattern || s->base->kind == Kind::Indexed) return nullptr;
        s->last_ = std::clamp(item(2).integer(), 0, 255);
        const Object table = item(3);
        if (table.isStream()) s->table_ = doc.bytes(table);
        else s->table_.assign(table.text().begin(), table.text().end());
        s->table_.resize((static_cast<size_t>(s->last_) + 1) * static_cast<size_t>(s->base->components), 0);
        return s;
    }
    if (kind == "Separation" || kind == "DeviceN") {
        s->kind = Kind::Tint;
        const Object names = item(1);
        s->components = kind == "DeviceN" ? static_cast<int>(std::min<size_t>(names.items().size(), kMostComponents)) : 1;
        s->none_ = names.isName("None");
        s->all_ = names.isName("All");
        s->base = load(doc, item(2), resources, depth + 1);
        s->tint_ = Function::load(doc, item(3));
        if (!s->base || s->base->kind == Kind::Pattern || s->base->kind == Kind::Indexed || s->components < 1) return nullptr;
        if (s->tint_ && (s->tint_->inputs() != s->components || s->tint_->outputs() < s->base->components)) s->tint_ = nullptr;
        return s;
    }
    if (kind == "Pattern") {
        s->kind = Kind::Pattern;
        s->base = load(doc, item(1), resources, depth + 1);
        s->components = s->base ? s->base->components : 0;
        return s;
    }
    return nullptr;
}

bool ColorSpace::leavesInks(const float* c, int mode) const {
    if (kind == Kind::Tint) return !all_;
    return kind == Kind::Cmyk && mode == 1 && !(c[0] > 0 && c[1] > 0 && c[2] > 0 && c[3] > 0);
}

gfx::Color ColorSpace::rgb(const float* c, const Rendering& how) const {
    if (profile_) return profile_->rgb(c, how);
    switch (kind) {
    case Kind::Icc: break;
    case Kind::Gray: return {unit(c[0]), unit(c[0]), unit(c[0]), 1};
    case Kind::Rgb: return {unit(c[0]), unit(c[1]), unit(c[2]), 1};
    case Kind::Cmyk: {
        const float k = 1 - unit(c[3]);
        return {(1 - unit(c[0])) * k, (1 - unit(c[1])) * k, (1 - unit(c[2])) * k, 1};
    }
    case Kind::CalGray: {
        const float v = encoded(std::pow(unit(c[0]), gamma_[0]));
        return {v, v, v, 1};
    }
    case Kind::CalRgb: {
        const float a = std::pow(unit(c[0]), gamma_[0]), b = std::pow(unit(c[1]), gamma_[1]), d = std::pow(unit(c[2]), gamma_[2]);
        const auto& m = matrix_;
        return fromXyz(m[0] * a + m[3] * b + m[6] * d, m[1] * a + m[4] * b + m[7] * d, m[2] * a + m[5] * b + m[8] * d, white_);
    }
    case Kind::Lab: {
        const float l = (std::clamp(c[0], 0.0f, 100.0f) + 16) / 116;
        const float a = l + std::min(std::max(c[1], range_[0]), range_[1]) / 500, b = l - std::min(std::max(c[2], range_[2]), range_[3]) / 200;
        const auto g = [](float x) { return x >= 6.0f / 29 ? x * x * x : 108.0f / 841 * (x - 4.0f / 29); };
        return fromXyz(white_[0] * g(a), white_[1] * g(l), white_[2] * g(b), white_);
    }
    case Kind::Indexed: {
        const size_t n = static_cast<size_t>(base->components), i = static_cast<size_t>(std::clamp(c[0], 0.0f, static_cast<float>(last_)));
        float v[kMostComponents] = {};
        for (size_t k = 0; k < n; ++k) {
            float low = 0, high = 1;
            base->decode(8, static_cast<int>(k), low, high);
            v[k] = low + static_cast<float>(table_[i * n + k]) / 255 * (high - low);
        }
        return base->rgb(v, how);
    }
    case Kind::Tint: {
        float v[kMostComponents] = {};
        if (tint_) (*tint_)(c, v);
        else {   // its function is lost: as much ink as there is of it
            const float ink = 1 - unit(c[0]);
            return {ink, ink, ink, 1};
        }
        gfx::Color out = base->rgb(v, how);
        if (none_) out.a = 0;
        return out;
    }
    case Kind::Pattern: break;
    }
    return {0, 0, 0, 1};
}

std::array<float, kMostComponents> ColorSpace::initial() const {
    std::array<float, kMostComponents> c{};
    if (kind == Kind::Cmyk) c[3] = 1;
    if (kind == Kind::Tint) c.fill(1);
    return c;
}

void ColorSpace::decode(int bits, int component, float& low, float& high) const {
    low = 0;
    high = 1;
    if (kind == Kind::Indexed) high = static_cast<float>((1 << std::min(bits, 16)) - 1);
    if (kind == Kind::Icc && profile_->isLab() && component < 3) {
        low = labRange_[static_cast<size_t>(component) * 2];
        high = labRange_[static_cast<size_t>(component) * 2 + 1];
    }
    if (kind == Kind::Lab) {
        if (component == 0) high = 100;
        else {
            low = range_[static_cast<size_t>(component) * 2 - 2];
            high = range_[static_cast<size_t>(component) * 2 - 1];
        }
    }
}

} // namespace bro::pdf::read
