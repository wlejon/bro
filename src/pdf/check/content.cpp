// What pages draw: their operators, and the colours, pictures, forms, fonts and
// marks those name.

#include "pdf/check/checker.h"

#include "pdf/read/image.h"

#include <algorithm>
#include <initializer_list>
#include <unordered_set>

namespace bro::pdf::check {

namespace {

constexpr int kDeepest = 24;      // contents within contents
constexpr size_t kMostSaved = 28; // graphics states, by 6.1.13

bool oneOf(const std::string& s, std::initializer_list<std::string_view> all) {
    return std::find(all.begin(), all.end(), std::string_view(s)) != all.end();
}

const std::unordered_set<std::string_view>& operators() {
    static const std::unordered_set<std::string_view> all = {
        "b", "B", "b*", "B*", "BDC", "BI", "BMC", "BT", "BX", "c", "cm", "CS", "cs", "d", "d0", "d1", "Do", "DP", "EMC", "ET", "EX",
        "f", "F", "f*", "G", "g", "gs", "h", "i", "j", "J", "K", "k", "l", "m", "M", "MP", "n", "q", "Q", "re", "RG", "rg", "ri", "s",
        "S", "SC", "sc", "SCN", "scn", "sh", "T*", "Tc", "Td", "TD", "Tf", "Tj", "TJ", "TL", "Tm", "Tr", "Ts", "Tw", "Tz", "v", "w",
        "W", "W*", "y", "'", "\""};
    return all;
}

Object nameOf(std::string_view s) { return Object::ofText(Object::Kind::Name, std::string(s)); }

} // namespace

// Contents as they are gone through.
class Checker::Reading {
public:
    Reading(Checker& c, const Frame& f, const Paint& paint) : c_(c), f_(f), now_(paint) {}

    void run(const read::Bytes& code) {
        read::Parser in(code.data(), code.size(), 0, false);
        std::vector<Object> args;
        for (uint32_t n = 0;;) {
            Object o = in.next();
            if (o.kind() == Object::Kind::End) return;
            if (o.kind() != Object::Kind::Keyword) {
                if (args.size() < 512) args.push_back(std::move(o));
                continue;
            }
            if (!(++n & 63) && c_.doc_.budget.spent()) return;
            if (o.isKeyword("BI")) {
                const Object picture = read::inlineImage(c_.doc_, in, code, f_.resources);
                if (!picture.isStream()) return;
                paints();
                c_.image(picture, 0, f_, true);
                if (stencil(picture)) c_.colour(now_.fill, f_);
            } else {
                operate(o.text(), args);
            }
            args.clear();
        }
    }

private:
    struct Mark {
        Cover cover;   // Cover::None: it says nothing of it
    };

    Cover cover() const {
        for (size_t k = marks_.size(); k-- > 0;)
            if (marks_[k].cover != Cover::None) return marks_[k].cover;
        return f_.cover;
    }
    void paints() {
        if (cover() == Cover::None) c_.fail(R::Tagged, {}, f_.stream, f_.page);
    }
    bool stencil(const Object& image) {
        return c_.at(image, image.dict().has("ImageMask") ? "ImageMask" : "IM").boolean();
    }

    void mark(const std::vector<Object>& a, bool named) {
        Mark m{Cover::None};
        if (!a.empty() && a[0].isName("Artifact")) m.cover = Cover::Decoration;
        if (named && a.size() >= 2) {
            const Object given = a[1].isName() ? c_.doc_.resolve(c_.resource(f_, "Properties", a[1].text())) : a[1];
            const Object id = c_.at(given, "MCID");
            if (m.cover == Cover::None && id.isInt() && c_.marks_.count({f_.stream, id.integer()})) m.cover = Cover::Real;
        }
        const Cover in = cover();
        if (m.cover != Cover::None && in != Cover::None && in != m.cover) c_.fail(R::TaggedApart, {}, f_.stream, f_.page);
        marks_.push_back(m);
    }

    void show(const std::string& s) {
        paints();
        if (!now_.font) return;
        FontUse& use = *now_.font;
        if (now_.mode != 3 && now_.mode != 7) {
            use.drawn = true;
            const int how = now_.mode & 3;
            if (how == 0 || how == 2) c_.colour(now_.fill, f_);
            if (how == 1 || how == 2) c_.colour(now_.line, f_);
        }
        if (use.page < 0) use.page = f_.page;
        for (size_t at = 0; at < s.size();) {
            const read::Font::Char c = use.font->next(s, at);
            use.codes.emplace(c.code, c.length);
        }
    }

    void operate(const std::string& word, std::vector<Object>& a) {
        const auto name = [&]() -> const std::string& {
            static const std::string none;
            return a.empty() ? none : a.back().text();
        };
        const bool fills = oneOf(word, {"f", "F", "f*", "B", "B*", "b", "b*"}), strokes = oneOf(word, {"S", "s", "B", "B*", "b", "b*"});
        if (fills || strokes) {
            paints();
            if (fills) c_.colour(now_.fill, f_);
            if (strokes) c_.colour(now_.line, f_);
        } else if (word == "q") {
            if (saved_.size() == kMostSaved) c_.fail(R::Limits, "graphics states saved more than 28 deep", f_.stream, f_.page);
            if (saved_.size() < 4096) saved_.push_back(now_);
        } else if (word == "Q") {
            if (saved_.empty()) return;
            now_ = std::move(saved_.back());
            saved_.pop_back();
        } else if (word == "g" || word == "rg" || word == "k") {
            now_.fill = nameOf(word == "g" ? "DeviceGray" : word == "rg" ? "DeviceRGB" : "DeviceCMYK");
        } else if (word == "G" || word == "RG" || word == "K") {
            now_.line = nameOf(word == "G" ? "DeviceGray" : word == "RG" ? "DeviceRGB" : "DeviceCMYK");
        } else if (word == "cs" || word == "CS") {
            Object space = nameOf(name());
            if (!oneOf(name(), {"DeviceGray", "DeviceRGB", "DeviceCMYK", "Pattern"})) space = c_.resource(f_, "ColorSpace", name());
            (word == "cs" ? now_.fill : now_.line) = space;
        } else if (word == "scn" || word == "SCN") {
            if (!a.empty() && a.back().isName()) c_.pattern(c_.resource(f_, "Pattern", name()), f_, now_);
        } else if (word == "sh") {
            paints();
            c_.shading(c_.doc_.resolve(c_.resource(f_, "Shading", name())), f_);
        } else if (word == "gs") {
            c_.graphicsState(c_.doc_.resolve(c_.resource(f_, "ExtGState", name())), f_, now_);
        } else if (word == "ri") {
            if (!a.empty()) c_.intent(a.back(), f_.stream, f_.page);
        } else if (word == "Do") {
            const Object raw = c_.resource(f_, "XObject", name()), o = c_.doc_.resolve(raw);
            if (c_.at(o, "Subtype").isName("Image")) {
                paints();
                c_.image(o, raw.ref().num, f_, false);
                if (stencil(o)) c_.colour(now_.fill, f_);
            } else {
                c_.form(raw, f_, now_, cover());
            }
        } else if (word == "Tf") {
            if (a.size() >= 2) now_.font = c_.fontOf(c_.resource(f_, "Font", a[a.size() - 2].text()), f_, a[a.size() - 2].text());
        } else if (word == "Tr") {
            now_.mode = a.empty() ? 0 : a.back().integer();
        } else if (word == "Tj" || word == "'" || word == "\"") {
            if (!a.empty()) show(a.back().text());
        } else if (word == "TJ") {
            if (!a.empty())
                for (const Object& o : a.back().items())
                    if (o.isString()) show(o.text());
        } else if (word == "BMC" || word == "BDC") {
            mark(a, word == "BDC");
        } else if (word == "EMC") {
            if (!marks_.empty()) marks_.pop_back();
        } else if (!operators().count(word)) {
            c_.fail(R::Operators, word, f_.stream, f_.page);
        }
    }

    Checker& c_;
    const Frame f_;
    Paint now_;
    std::vector<Paint> saved_;
    std::vector<Mark> marks_;
};

void Checker::contents(int page) {
    const read::Page p = doc_.pages()[static_cast<size_t>(page)];
    const Object c = at(p.dict, "Contents");
    read::Bytes all;
    if (c.isStream()) all = doc_.bytes(c);
    else
        for (const Object& part : doc_.list(c)) {
            const read::Bytes b = doc_.bytes(part);
            all.insert(all.end(), b.begin(), b.end());
            all.push_back('\n');
        }
    transparent_ = false;
    Frame f;
    f.resources = p.resources;
    f.own = p.dict.dict().has("Resources");
    f.page = page;
    f.stream = p.ref.num;
    Reading(*this, f, Paint{}).run(all);
    if (transparent_ && !intentComponents_ && at(at(p.dict, "Group"), "CS").isNull()) fail(R::BlendSpace, {}, p.ref.num, page);
}

void Checker::form(const Object& raw, const Frame& from, const Paint& paint, Cover cover) {
    const Object o = doc_.resolve(raw);
    if (!o.isStream() || from.depth >= kDeepest || doc_.budget.spent()) return;
    const int num = raw.ref().num;
    if (o.dict().has("OPI") || o.dict().has("PS") || at(o, "Subtype2").isName("PS") || at(o, "Subtype").isName("PS")) fail(R::FormKeys, {}, num, from.page);
    if (o.dict().has("Ref")) {
        fail(R::FormKeys, "Ref", num, from.page);
        fail(R::ReferenceForm, {}, num, from.page);
    }
    if (num) ++drawn_[num];
    // Read again only where it is drawn under other marks.
    if (num && !readForms_.insert({num, cover}).second) return;
    Frame f = from;
    f.own = at(o, "Resources").isDict();
    if (f.own) f.resources = at(o, "Resources");
    f.stream = num ? num : from.stream;
    f.cover = cover;
    ++f.depth;
    Reading(*this, f, paint).run(doc_.bytes(o));
}

Object Checker::resource(const Frame& f, std::string_view kind, const std::string& name) {
    const Object all = at(f.resources, kind);
    const Object found = all.dict()[name];
    if (found.isNull()) fail(R::Resources, std::string(kind) + " " + name + " is in none", f.stream, f.page);
    else if (!f.own) fail(R::Resources, std::string(kind) + " " + name + " is in another's", f.stream, f.page);
    return found;
}

// ---- Colours ---------------------------------------------------------------

void Checker::device(char kind, const Frame& f) {
    const std::string key = std::string("Default") + (kind == 'G' ? "Gray" : kind == 'C' ? "CMYK" : "RGB");
    const Object said = at(at(f.resources, "ColorSpace"), key);
    if (said.isArray()) return;
    const bool known = kind == 'G' ? intentComponents_ != 0 : intentComponents_ == (kind == 'C' ? 4 : 3);
    if (!known) fail(R::DeviceColour, kind == 'G' ? "DeviceGray" : kind == 'C' ? "DeviceCMYK" : "DeviceRGB", f.stream, f.page);
}

void Checker::colour(const Object& given, const Frame& f, int depth) {
    if (depth > 8) return;
    const Object space = doc_.resolve(given);
    if (space.isNull() || oneOf(space.text(), {"DeviceGray", "G"})) return device('G', f);
    if (oneOf(space.text(), {"DeviceRGB", "RGB"})) return device('R', f);
    if (oneOf(space.text(), {"DeviceCMYK", "CMYK"})) return device('C', f);
    if (!space.isArray() || space.items().empty()) return;
    const int num = given.ref().num;
    const std::vector<Object>& items = space.items();
    const std::string kind = doc_.resolve(items[0]).text();
    const auto item = [&](size_t i) { return i < items.size() ? items[i] : Object(); };
    if (kind == "ICCBased") {
        const int profile = item(1).ref().num;
        if (profile && !readSpaces_.insert(profile).second) return;
        const Object s = doc_.resolve(item(1));
        std::string why;
        if (!goodProfile(s, at(s, "N").integer(), false, why)) fail(R::IccProfile, why, profile, f.page);
        return;   // the same on every page
    }
    if (kind == "Indexed" || kind == "I" || kind == "Pattern") {
        if (items.size() > 1) colour(item(1), f, depth + 1);
    } else if (kind == "Separation") {
        colour(item(2), f, depth + 1);
    } else if (kind == "DeviceN") {
        colour(item(2), f, depth + 1);
        const std::vector<Object> names = doc_.list(item(1));
        if (names.size() > 32) fail(R::Limits, "more than 32 colourants", num, f.page);
        const Object more = doc_.resolve(item(4)), described = at(more, "Colorants"), process = at(at(more, "Process"), "Components");
        for (const Object& n : names) {
            if (oneOf(n.text(), {"None", "Cyan", "Magenta", "Yellow", "Black"}) || described.dict().has(n.text())) continue;
            const std::vector<Object> parts = doc_.list(process);
            if (std::none_of(parts.begin(), parts.end(), [&](const Object& p) { return p.isName(n.text()); })) fail(R::SpotColour, n.text(), num, f.page);
        }
    } else if (kind.compare(0, 6, "Device") == 0) {   // [/DeviceRGB]
        colour(items[0], f, depth + 1);
    }
}

void Checker::intent(const Object& name, int num, int page) {
    if (!oneOf(name.text(), {"RelativeColorimetric", "AbsoluteColorimetric", "Perceptual", "Saturation"})) fail(R::Intent, name.text(), num, page);
}

void Checker::shading(const Object& s, const Frame& f) {
    if (s.dict().empty()) return;
    colour(s.dict()["ColorSpace"], f);
}

void Checker::pattern(const Object& raw, const Frame& f, const Paint& paint) {
    const Object o = doc_.resolve(raw);
    if (at(o, "PatternType").integer() == 2) {
        shading(at(o, "Shading"), f);
        Paint own = paint;
        if (const Object gs = at(o, "ExtGState"); gs.isDict()) graphicsState(gs, f, own);
    } else if (o.isStream()) {
        // What is drawn with it is marked, not the pattern itself.
        form(raw, f, Paint{}, Cover::Real);
    }
}

void Checker::graphicsState(const Object& gs, const Frame& f, Paint& paint) {
    for (const auto& [key, raw] : gs.dict().entries()) {
        const Object v = doc_.resolve(raw);
        if (key == "TR" || key == "HTP") fail(R::GraphicsState, key, f.stream, f.page);
        else if (key == "TR2" && !v.isName("Default")) fail(R::GraphicsState, key, f.stream, f.page);
        else if (key == "HT") {
            const int type = at(v, "HalftoneType").integer(1);
            if ((type != 1 && type != 5) || v.dict().has("HalftoneName")) fail(R::GraphicsState, key, f.stream, f.page);
        } else if (key == "RI") {
            intent(v, f.stream, f.page);
        } else if (key == "BM") {
            const std::vector<Object> modes = v.isArray() ? doc_.list(v) : std::vector<Object>{v};
            for (const Object& m : modes) {
                if (!oneOf(m.text(), {"Normal", "Compatible"})) transparent_ = true;
                if (!oneOf(m.text(), {"Normal", "Compatible", "Multiply", "Screen", "Overlay", "Darken", "Lighten", "ColorDodge", "ColorBurn", "HardLight",
                                      "SoftLight", "Difference", "Exclusion", "Hue", "Saturation", "Color", "Luminosity"}))
                    fail(R::Blend, m.text(), f.stream, f.page);
            }
        } else if (key == "ca" || key == "CA") {
            if (v.number(1) < 1) transparent_ = true;
        } else if (key == "SMask" && v.isDict()) {
            transparent_ = true;
            form(v.dict()["G"], f, Paint{}, Cover::Real);   // it hides, and says nothing
        } else if (key == "Font" && !v.items().empty()) {
            paint.font = fontOf(v.items()[0], f, "of a graphics state");
        }
    }
}

// ---- Pictures --------------------------------------------------------------

void Checker::image(const Object& o, int num, const Frame& f, bool within) {
    const Dict& d = o.dict();
    const auto either = [&](std::string_view full, std::string_view brief) { return d.has(full) || !within ? d[full] : d[brief]; };
    const bool mask = doc_.resolve(either("ImageMask", "IM")).boolean();
    if (!mask) {
        Object space = either("ColorSpace", "CS");
        if (within && space.isName() && !oneOf(space.text(), {"DeviceGray", "G", "DeviceRGB", "RGB", "DeviceCMYK", "CMYK"}))
            space = resource(f, "ColorSpace", space.text());
        if (!space.isNull()) colour(space, f);
    }
    if (within) {
        std::vector<Object> filters = doc_.list(either("Filter", "F"));
        if (const Object one = doc_.resolve(either("Filter", "F")); one.isName()) filters = {one};
        for (const Object& x : filters)
            if (oneOf(x.text(), {"LZW", "LZWDecode", "Crypt"})) fail(R::InlineFilter, x.text(), f.stream, f.page);
    }
    if (d.has("SMask")) transparent_ = true;
    if (num && !readImages_.insert(num).second) return;
    if (d.has("Alternates") || d.has("OPI")) fail(R::ImageKeys, d.has("OPI") ? "OPI" : "Alternates", num, f.page);
    if (doc_.resolve(either("Interpolate", "I")).boolean()) fail(R::ImageKeys, "Interpolate", num, f.page);
    if (const Object i = doc_.resolve(d["Intent"]); !i.isNull()) intent(i, num, f.page);
    if (const Object bits = doc_.resolve(either("BitsPerComponent", "BPC")); !mask && bits.isInt()) {
        const int n = bits.integer();
        if (n != 1 && n != 2 && n != 4 && n != 8 && n != 16) fail(R::ImageKeys, std::to_string(n) + " bits to a component", num, f.page);
    }
    jpeg2000(o, num, f.page);
    for (const char* key : {"SMask", "Mask"}) {
        const Object under = doc_.resolve(d[key]);
        if (under.isStream()) image(under, d[key].ref().num, f, false);
    }
}

void Checker::jpeg2000(const Object& o, int num, int page) {
    std::vector<Object> filters = doc_.list(o.dict()["Filter"]);
    if (const Object one = at(o, "Filter"); one.isName()) filters = {one};
    if (filters.empty() || !filters.back().isName("JPXDecode")) return;
    const read::Bytes b = doc_.bytes(o);
    const auto u16 = [&](size_t i) { return i + 2 <= b.size() ? b[i] << 8 | b[i + 1] : 0; };
    // The image header box is the first of the header's, wherever that is.
    static constexpr std::string_view kHeader = "ihdr";
    const auto at = std::search(b.begin(), b.end(), kHeader.begin(), kHeader.end(), [](uint8_t x, char y) { return x == static_cast<uint8_t>(y); });
    if (at == b.end()) {
        fail(R::Jpeg2000, "it has no image header", num, page);
        return;
    }
    const size_t from = static_cast<size_t>(at - b.begin()) + 4;
    int channels = u16(from + 8);
    const int depth = from + 10 < b.size() ? b[from + 10] : 0;
    if (channels == 2 || channels == 5) --channels;   // and an opacity
    if (channels != 1 && channels != 3 && channels != 4) fail(R::Jpeg2000, std::to_string(channels) + " channels", num, page);
    if (depth != 255 && (depth & 127) + 1 > 38) fail(R::Jpeg2000, std::to_string((depth & 127) + 1) + " bits", num, page);
}

// ---- Fonts -----------------------------------------------------------------

std::shared_ptr<Checker::FontUse> Checker::fontOf(const Object& raw, const Frame& f, const std::string& name) {
    const Object dict = doc_.resolve(raw);
    if (!dict.isDict()) return nullptr;
    const int num = raw.ref().num;
    const std::string key = num ? std::to_string(num) : std::to_string(f.stream) + " " + name;
    std::shared_ptr<FontUse>& use = fontsBy_[key];
    if (!use) {
        use = std::make_shared<FontUse>();
        use->dict = dict;
        use->num = num;
        use->font = read::Font::load(doc_, dict);
        fonts_.push_back(use);
    }
    return use;
}

} // namespace bro::pdf::check
