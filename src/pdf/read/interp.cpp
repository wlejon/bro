#include "pdf/read/image.h"
#include "pdf/read/interp.h"

#include <algorithm>
#include <cmath>

namespace bro::pdf::read {

namespace {

constexpr int kDeepest = 24;         // contents within contents
constexpr size_t kMostStates = 4096;

/// An operator's name as a number, to switch on.
constexpr uint32_t op(std::string_view s) {
    uint32_t v = 0;
    for (const char c : s) v = v << 8 | static_cast<uint8_t>(c);
    return s.size() > 3 ? 0xFFFFFFFF : v;
}

gfx::Blend blendOf(const std::string& n) {
    using B = gfx::Blend;
    static const std::unordered_map<std::string_view, B> all = {
        {"Multiply", B::Multiply},     {"Screen", B::Screen},         {"Overlay", B::Overlay},       {"Darken", B::Darken},
        {"Lighten", B::Lighten},       {"ColorDodge", B::ColorDodge}, {"ColorBurn", B::ColorBurn},   {"HardLight", B::HardLight},
        {"SoftLight", B::SoftLight},   {"Difference", B::Difference}, {"Exclusion", B::Exclusion},   {"Hue", B::Hue},
        {"Saturation", B::Saturation}, {"Color", B::Color},           {"Luminosity", B::Luminosity}};
    const auto it = all.find(n);
    return it == all.end() ? B::SrcOver : it->second;
}

gfx::Matrix matrixOf(const std::vector<double>& v) {
    const auto f = [&](size_t i) { return static_cast<float>(std::clamp(v[i], -1e9, 1e9)); };
    return v.size() >= 6 ? gfx::Matrix{f(0), f(1), f(2), f(3), f(4), f(5)} : gfx::Matrix{};
}

} // namespace

Interpreter::Interpreter(Document& doc, const Page& page, gfx::Canvas* canvas, const gfx::Matrix& view, Collected* collected)
    : doc_(doc), page_(page), canvas_(canvas), view_(view), collected_(collected) {
    s_.ctm = parent_ = page.toTopLeft();
    if (canvas_) for (const Object& i : doc_.list(doc_.catalog().dict()["OutputIntents"])) overprint_ = overprint_ || doc_.at(i, "S").isName("GTS_PDFX");
    toCanvas();
}
Interpreter::~Interpreter() = default;

void Interpreter::contents() {
    const Object c = doc_.at(page_.dict, "Contents");
    Bytes all;
    if (c.isStream()) all = doc_.bytes(c);
    else
        for (const Object& part : doc_.list(c)) {
            const Bytes b = doc_.bytes(part);
            all.insert(all.end(), b.begin(), b.end());
            all.push_back('\n');
        }
    pushState();
    run(all, page_.resources);
    popState();
    if (doc_.budget.spent()) doc_.problem("a page took too long, and is not all there");
}

void Interpreter::pushState() {
    stack_.push_back(s_);
    if (canvas_) canvas_->save();
}
void Interpreter::popState() {
    if (stack_.empty()) return;
    s_ = std::move(stack_.back());
    stack_.pop_back();
    if (canvas_) canvas_->restore();
}

void Interpreter::run(const Bytes& code, const Object& resources) {
    if (depth_ >= kDeepest || doc_.budget.spent()) return;
    ++depth_;
    const size_t floor = std::exchange(floor_, stack_.size()), marks = marked_.size();
    const gfx::Path path = std::exchange(path_, gfx::Path()), textClip = std::exchange(textClip_, gfx::Path());
    const std::optional<gfx::FillRule> clip = std::exchange(clip_, std::nullopt);
    const gfx::Matrix tm = tm_, lm = lm_;
    const int fixedInk = fixedInk_;

    Parser in(code.data(), code.size(), 0, false);
    std::vector<Object> args;
    for (uint32_t n = 0;; ) {
        Object o = in.next();
        if (o.kind() == Object::Kind::End) break;
        if (o.kind() != Object::Kind::Keyword) {
            if (args.size() < 128) args.push_back(std::move(o));
            continue;
        }
        if (!(++n & 63) && doc_.budget.spent()) break;
        if (o.isKeyword("BI")) {
            if (!inlineImage(in, code, resources)) break;
        } else {
            operate(o.text(), args, resources);
        }
        args.clear();
    }

    while (marked_.size() > marks) endMarked();
    while (stack_.size() > floor_) popState();
    floor_ = floor;
    path_ = path;
    textClip_ = textClip;
    clip_ = clip;
    tm_ = tm;
    lm_ = lm;
    fixedInk_ = fixedInk;
    --depth_;
}

void Interpreter::operate(const std::string& word, std::vector<Object>& a, const Object& resources) {
    const auto n = [&](size_t i) { return number(a, i); };
    const auto p = [&](size_t i) { return gfx::Point{n(i), n(i + 1)}; };
    const auto name = [&]() -> const std::string& {
        static const std::string none;
        return a.empty() ? none : a.back().text();
    };
    switch (op(word)) {
    case op("q"):
        if (stack_.size() < kMostStates) pushState();
        break;
    case op("Q"):
        if (stack_.size() > floor_) popState();
        break;
    case op("cm"):
        if (a.size() >= 6) {
            s_.ctm = s_.ctm * gfx::Matrix{n(0), n(1), n(2), n(3), n(4), n(5)};
            toCanvas();
        }
        break;
    case op("w"): s_.stroke.width = std::fabs(n(0)); break;
    case op("J"): s_.stroke.cap = n(0) == 1 ? gfx::Stroke::Cap::Round : n(0) == 2 ? gfx::Stroke::Cap::Square : gfx::Stroke::Cap::Butt; break;
    case op("j"): s_.stroke.join = n(0) == 1 ? gfx::Stroke::Join::Round : n(0) == 2 ? gfx::Stroke::Join::Bevel : gfx::Stroke::Join::Miter; break;
    case op("M"): s_.stroke.miterLimit = std::max(1.0f, n(0)); break;
    case op("d"): {
        s_.stroke.dash.clear();
        float sum = 0;
        if (!a.empty()) for (const Object& o : a[0].items()) {
            const float v = std::fabs(static_cast<float>(o.number()));
            if (s_.stroke.dash.size() < 64) s_.stroke.dash.push_back(v);
            sum += v;
        }
        if (s_.stroke.dash.size() & 1) {
            const std::vector<float> once = s_.stroke.dash;
            s_.stroke.dash.insert(s_.stroke.dash.end(), once.begin(), once.end());
        }
        if (!(sum > 0)) s_.stroke.dash.clear();
        s_.stroke.dashOffset = n(1);
        break;
    }
    case op("gs"): graphicsState(doc_.at(doc_.at(resources, "ExtGState"), name()), resources); break;

    case op("m"): path_.moveTo(p(0)); break;
    case op("l"): path_.lineTo(p(0)); break;
    case op("c"): path_.cubicTo(p(0), p(2), p(4)); break;
    case op("v"): path_.cubicTo(path_.lastPoint().value_or(p(0)), p(0), p(2)); break;
    case op("y"): path_.cubicTo(p(0), p(2), p(2)); break;
    case op("h"): path_.close(); break;
    case op("re"): {
        const float x = n(0), y = n(1), w = n(2), h = n(3);
        path_.moveTo(x, y).lineTo(x + w, y).lineTo(x + w, y + h).lineTo(x, y + h).close();
        break;
    }
    case op("S"): finishPath(false, true, gfx::FillRule::NonZero); break;
    case op("s"): path_.close(); finishPath(false, true, gfx::FillRule::NonZero); break;
    case op("f"):
    case op("F"): finishPath(true, false, gfx::FillRule::NonZero); break;
    case op("f*"): finishPath(true, false, gfx::FillRule::EvenOdd); break;
    case op("B"): finishPath(true, true, gfx::FillRule::NonZero); break;
    case op("B*"): finishPath(true, true, gfx::FillRule::EvenOdd); break;
    case op("b"): path_.close(); finishPath(true, true, gfx::FillRule::NonZero); break;
    case op("b*"): path_.close(); finishPath(true, true, gfx::FillRule::EvenOdd); break;
    case op("n"): finishPath(false, false, gfx::FillRule::NonZero); break;
    case op("W"): clip_ = gfx::FillRule::NonZero; break;
    case op("W*"): clip_ = gfx::FillRule::EvenOdd; break;

    case op("g"): setDevice(s_.fill, ColorSpace::Kind::Gray, a, resources); break;
    case op("G"): setDevice(s_.line, ColorSpace::Kind::Gray, a, resources); break;
    case op("rg"): setDevice(s_.fill, ColorSpace::Kind::Rgb, a, resources); break;
    case op("RG"): setDevice(s_.line, ColorSpace::Kind::Rgb, a, resources); break;
    case op("k"): setDevice(s_.fill, ColorSpace::Kind::Cmyk, a, resources); break;
    case op("K"): setDevice(s_.line, ColorSpace::Kind::Cmyk, a, resources); break;
    case op("ri"): setRendering({intentOf(name()), s_.how.blackPoint}); break;
    case op("cs"): if (!a.empty()) setSpace(s_.fill, a.back(), resources); break;
    case op("CS"): if (!a.empty()) setSpace(s_.line, a.back(), resources); break;
    case op("sc"):
    case op("scn"): setColour(s_.fill, a, resources); break;
    case op("SC"):
    case op("SCN"): setColour(s_.line, a, resources); break;
    case op("sh"): shade(doc_.at(doc_.at(resources, "Shading"), name()), resources); break;

    case op("Do"): xobject(doc_.at(doc_.at(resources, "XObject"), name()), resources); break;
    case op("BMC"): beginMarked(a, resources, false); break;
    case op("BDC"): beginMarked(a, resources, true); break;
    case op("EMC"): if (!marked_.empty()) endMarked(); break;
    case op("d1"): ++fixedInk_; break;   // a stencil of a glyph, until its contents end
    default: textOperator(word, a, resources); break;
    }
}

void Interpreter::graphicsState(const Object& gs, const Object& resources) {
    for (const auto& [key, raw] : gs.dict().entries()) {
        const Object v = doc_.resolve(raw);
        const float f = static_cast<float>(std::clamp(v.number(), -1e9, 1e9));
        if (key == "ca") s_.fillAlpha = std::clamp(f, 0.0f, 1.0f);
        else if (key == "CA") s_.lineAlpha = std::clamp(f, 0.0f, 1.0f);
        else if (key == "BM") s_.blend = blendOf(v.isArray() && !v.items().empty() ? doc_.resolve(v.items()[0]).text() : v.text());
        else if (key == "OP") {
            s_.overLine = v.boolean();
            if (!gs.dict().has("op")) s_.overFill = v.boolean();
        } else if (key == "op") s_.overFill = v.boolean();
        else if (key == "OPM") s_.overMode = v.integer();
        else if (key == "RI") setRendering({intentOf(v.text()), s_.how.blackPoint});
        else if (key == "UseBlackPtComp") setRendering({s_.how.intent, !v.isName("OFF")});
        else if (key == "SMask") {
            s_.mask = nullptr;
            if (v.isDict() && canvas_) {
                s_.mask = std::make_shared<Mask>();
                s_.mask->dict = v;
                s_.mask->ctm = s_.ctm;
            }
        } else if (key == "Font" && v.items().size() >= 2) {
            s_.font = fontOf(v.items()[0]);
            s_.size = static_cast<float>(doc_.resolve(v.items()[1]).number());
        } else {
            std::vector<Object> a{v};
            if (key == "LW") operate("w", a, resources);
            else if (key == "LC") operate("J", a, resources);
            else if (key == "LJ") operate("j", a, resources);
            else if (key == "ML") operate("M", a, resources);
            else if (key == "D") {
                a = doc_.list(v);
                operate("d", a, resources);
            }
        }
    }
}

// ---- Forms and images ------------------------------------------------------

void Interpreter::xobject(const Object& o, const Object& resources) {
    if (!o.isStream()) return;
    const bool hides = o.dict().has("OC") && layerHidden(o.dict()["OC"]);
    if (hides) return;
    const Object kind = doc_.at(o, "Subtype");
    if (kind.isName("Image")) image(o, resources);
    else if (kind.isName("Form") || o.dict().has("BBox")) form(o, resources, gfx::Matrix());
}

void Interpreter::form(const Object& o, const Object& resources, const gfx::Matrix& before) {
    if (depth_ >= kDeepest || doc_.budget.spent()) return;
    const Bytes code = doc_.bytes(o);
    const Object own = doc_.at(o, "Resources"), group = doc_.at(o, "Group");
    pushState();
    s_.ctm = s_.ctm * before * matrixOf(doc_.numbers(o.dict()["Matrix"]));
    toCanvas();
    const std::vector<double> b = doc_.numbers(o.dict()["BBox"]);
    gfx::Rect box;
    if (b.size() >= 4) {
        box = gfx::Rect{static_cast<float>(b[0]), static_cast<float>(b[1]), static_cast<float>(b[2]), static_cast<float>(b[3])}.sorted();
        if (canvas_) canvas_->clipRect(box);
        recordClip(gfx::Path().addRect(box), s_.ctm);
    }
    // A transparency group is mixed with what is below as one thing.
    const bool grouped = drawing() && doc_.at(group, "S").isName("Transparency") &&
                         (s_.fillAlpha < 1 || s_.blend != gfx::Blend::SrcOver || s_.mask || doc_.at(group, "I").boolean() || doc_.at(group, "K").boolean());
    const gfx::Matrix parent = std::exchange(parent_, s_.ctm);
    const int stream = std::exchange(stream_, o.stream() ? o.stream()->id.num : 0);
    const auto inside = [&] {
        s_.fillAlpha = s_.lineAlpha = 1;
        s_.blend = gfx::Blend::SrcOver;
        s_.mask = nullptr;
        run(code, own.isDict() ? own : resources);
    };
    if (grouped) {
        gfx::Layer layer;
        layer.alpha = s_.fillAlpha;
        const State outer = s_;
        masked([&](gfx::Blend blend) {
            layer.blend = blend;
            canvas_->setMatrix(view_ * s_.ctm);
            if (!box.empty()) layer.bounds = box;
            canvas_->saveLayer(layer);
            recordGroup(layer.alpha, s_.blend);
            inside();
            recordGroupEnd();
            canvas_->restore();
            s_ = outer;
        });
    } else {
        run(code, own.isDict() ? own : resources);
    }
    parent_ = parent;
    stream_ = stream;
    popState();
    toCanvas();
}

bool Interpreter::inlineImage(Parser& in, const Bytes& code, const Object& resources) {
    const Object o = read::inlineImage(doc_, in, code, resources);
    if (o.isStream()) image(o, resources);
    return o.isStream();
}

// ---- Marked content and layers ---------------------------------------------

bool Interpreter::layerHidden(const Object& reference) {
    if (!layersRead_) {
        layersRead_ = true;
        const Object properties = doc_.at(doc_.catalog(), "OCProperties"), config = doc_.at(properties, "D");
        const auto each = [&](const Object& list, bool hides) {
            const Object l = doc_.resolve(list);
            for (const Object& o : l.items()) if (o.isRef()) layers_[o.ref().num] = hides;
        };
        if (doc_.at(config, "BaseState").isName("OFF")) each(properties.dict()["OCGs"], true);
        each(config.dict()["ON"], false);
        each(config.dict()["OFF"], true);
    }
    const auto hidden = [&](const Object& o) {
        const auto it = layers_.find(o.ref().num);
        return o.isRef() && it != layers_.end() && it->second;
    };
    const Object o = doc_.resolve(reference);
    if (!doc_.at(o, "Type").isName("OCMD")) return hidden(reference);
    const Object& groups = o.dict()["OCGs"];
    if (groups.isRef() && !doc_.resolve(groups).isArray()) return hidden(groups);
    const Object list = doc_.resolve(groups);
    size_t off = 0;
    for (const Object& g : list.items()) off += hidden(g) ? 1 : 0;
    const size_t all = list.items().size();
    const std::string policy = doc_.at(o, "P").text();
    if (!all) return false;
    if (policy == "AllOn") return off > 0;
    if (policy == "AnyOff") return off == 0;
    if (policy == "AllOff") return off < all;
    return off == all;
}

void Interpreter::beginMarked(const std::vector<Object>& a, const Object& resources, bool named) {
    Marked m;
    m.outer = mark_;
    if (collected_ && !a.empty() && a[0].isName("Artifact")) mark_ = kArtifact;
    if (named && a.size() >= 2 && marked_.size() < 1000) {
        const bool optional = a[0].isName("OC");
        const Object raw = a[1].isName() ? doc_.at(resources, "Properties").dict()[a[1].text()] : a[1];
        if (optional) {
            m.hides = layerHidden(raw);
        } else if (collected_) {
            const Object properties = doc_.resolve(raw);
            if (properties.dict().has("ActualText")) {
                m.actual = true;
                m.text = fromUtf8(textString(doc_.at(properties, "ActualText").text()));
                m.from = collected_->glyphs.size();
            }
            if (const Object id = doc_.at(properties, "MCID"); id.isInt() && mark_ != kArtifact && collected_->marks.size() < 1'000'000) {
                mark_ = static_cast<int>(collected_->marks.size());
                Mark mark;
                mark.stream = stream_;
                mark.id = id.integer();
                collected_->marks.push_back(mark);
            }
        }
    }
    if (m.hides) ++hidden_;
    marked_.push_back(std::move(m));
}

void Interpreter::endMarked() {
    const Marked m = std::move(marked_.back());
    marked_.pop_back();
    mark_ = m.outer;
    if (m.hides) --hidden_;
    if (!m.actual || !collected_ || m.from >= collected_->glyphs.size()) return;
    // The first glyph says it all, as wide as they are together where they are on one line.
    std::vector<Glyph>& g = collected_->glyphs;
    Glyph& first = g[m.from];
    for (size_t i = m.from + 1; i < g.size(); ++i) {
        const gfx::Point away = g[i].at - first.at;
        const float end = gfx::dot(away, first.along) + g[i].width;
        if (std::fabs(gfx::cross(first.along, away)) < first.size * 0.5f && end > first.width) first.width = end;
    }
    first.text = m.text;
    g.resize(m.from + 1);
}

// ---- Annotations -----------------------------------------------------------

void Interpreter::annotations() {
    const Object annots = doc_.at(page_.dict, "Annots");
    size_t count = 0;
    for (const Object& raw : annots.items()) {
        if (++count > 20'000 || doc_.budget.spent()) return;
        const Object a = doc_.resolve(raw);
        if (!a.isDict() || doc_.at(a, "Subtype").isName("Popup")) continue;
        if (doc_.at(a, "F").integer() & (2 | 32)) continue;   // hidden, or not to be viewed
        if (a.dict().has("OC") && layerHidden(a.dict()["OC"])) continue;
        const std::vector<double> r = doc_.numbers(a.dict()["Rect"]);
        if (r.size() < 4) continue;
        const gfx::Rect place = gfx::Rect{static_cast<float>(r[0]), static_cast<float>(r[1]), static_cast<float>(r[2]), static_cast<float>(r[3])}.sorted();
        Object look = doc_.at(doc_.at(a, "AP"), "N");
        if (look.isDict()) look = doc_.at(look, doc_.at(a, "AS").text());
        if (!look.isStream()) {
            if (doc_.at(a, "Subtype").isName("Widget") && !a.dict().has("AP")) fieldAppearance(a, place);
            continue;
        }
        const std::vector<double> b = doc_.numbers(look.dict()["BBox"]);
        if (b.size() < 4) continue;
        const gfx::Rect box = matrixOf(doc_.numbers(look.dict()["Matrix"]))
                                  .map(gfx::Rect{static_cast<float>(b[0]), static_cast<float>(b[1]), static_cast<float>(b[2]), static_cast<float>(b[3])}.sorted());
        if (box.empty() || !place.finite()) continue;
        const float x = place.width() / box.width(), y = place.height() / box.height();
        form(look, page_.resources, gfx::Matrix{x, 0, 0, y, place.left - box.left * x, place.top - box.top * y});
    }
}

void Interpreter::fieldAppearance(const Object& widget, const gfx::Rect& box) {
    const Object acro = doc_.at(doc_.catalog(), "AcroForm");
    const auto inherited = [&](const char* key) {
        Object o = widget;
        for (int i = 0; i < 16 && o.isDict(); ++i) {
            if (o.dict().has(key)) return doc_.at(o, key);
            o = doc_.at(o, "Parent");
        }
        return doc_.at(acro, key);
    };
    const Object kind = inherited("FT"), value = inherited("V");
    const int flags = inherited("Ff").integer();
    if (!(kind.isName("Tx") || kind.isName("Ch")) || !value.isString() || flags & 8192) return;
    const std::string look = inherited("DA").text();
    const Object resources = doc_.at(acro, "DR");
    pushState();
    if (canvas_) canvas_->clipRect(box);
    run(Bytes(look.begin(), look.end()), resources);
    if (!s_.font) {
        Dict d;
        d.add("BaseFont", Object::ofText(Object::Kind::Name, "Helvetica"));
        d.add("Encoding", Object::ofText(Object::Kind::Name, "WinAnsiEncoding"));
        d.add("Subtype", Object::ofText(Object::Kind::Name, "Type1"));
        d.settle();
        s_.font = Font::load(doc_, Object::ofDict(std::move(d)));
    }
    std::vector<std::string> lines(1);
    for (const char32_t c : fromUtf8(textString(value.text()))) {
        if (c == '\n' || c == '\r') lines.emplace_back();
        else {
            int code = c < 256 ? static_cast<int>(c) : -1;
            for (int i = 0x80; code < 0 && i < 0xA0; ++i) if (encodedChar(Encoding::WinAnsi, i) == c) code = i;
            lines.back().push_back(static_cast<char>(code < 0 ? '?' : code));
        }
    }
    const bool several = flags & 4096;
    if (!(s_.size > 0)) s_.size = std::clamp(box.height() * (several ? 0.2f : 0.7f), 4.0f, 12.0f);
    const float ascent = s_.font->ascent() * s_.size, descent = s_.font->descent() * s_.size;
    float y = several ? box.bottom - 2 - ascent : (box.top + box.bottom - ascent - descent) / 2;
    const int align = inherited("Q").integer();
    for (const std::string& line : lines) {
        float width = 0;
        for (size_t at = 0; at < line.size();) width += s_.font->next(line, at).width * s_.size;
        const float x = align == 1 ? (box.left + box.right - width) / 2 : align == 2 ? box.right - 2 - width : box.left + 2;
        tm_ = lm_ = gfx::Matrix::translate(x, y);
        showText(line, resources);
        y -= s_.size * 1.15f;
        if (!several) break;
    }
    popState();
}

} // namespace bro::pdf::read
