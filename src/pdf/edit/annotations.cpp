#include "pdf/edit/annotations.h"

#include "pdf/edit/typeset.h"
#include "pdf/read/info.h"
#include "pdf/write/content.h"

#include "broimage/encode.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace bro::pdf::edit {

namespace {

constexpr size_t kMost = 50'000;
constexpr size_t kMostPoints = 200'000;

struct Kind {
    const char* ours;
    const char* theirs;
};
constexpr Kind kKinds[] = {{"highlight", "Highlight"}, {"underline", "Underline"}, {"strikeout", "StrikeOut"}, {"squiggly", "Squiggly"},
                           {"note", "Text"},           {"text", "FreeText"},       {"ink", "Ink"},             {"line", "Line"},
                           {"polyline", "PolyLine"},   {"polygon", "Polygon"},     {"rectangle", "Square"},    {"ellipse", "Circle"},
                           {"stamp", "Stamp"},         {"link", "Link"}};

std::string typeOf(const std::string& subtype) {
    for (const Kind& k : kKinds) if (subtype == k.theirs) return k.ours;
    std::string out = subtype;
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

const Page& pageAt(Document& doc, int page) {
    const std::vector<Page>& pages = doc.pages();
    if (page < 0 || static_cast<size_t>(page) >= pages.size()) throw Refused{"there is no page " + std::to_string(page + 1)};
    return pages[static_cast<size_t>(page)];
}

gfx::Rect rectOf(const std::vector<double>& r, size_t at = 0) {
    const auto f = [&](size_t i) { return static_cast<float>(std::clamp(r[at + i], -1e7, 1e7)); };
    return gfx::Rect{f(0), f(1), f(2), f(3)}.sorted();
}

std::vector<gfx::Point> pointsOf(const std::vector<double>& v, const gfx::Matrix& m) {
    std::vector<gfx::Point> out;
    for (size_t i = 0; i + 1 < v.size() && out.size() < kMostPoints; i += 2)
        out.push_back(m.map(gfx::Point{static_cast<float>(std::clamp(v[i], -1e7, 1e7)), static_cast<float>(std::clamp(v[i + 1], -1e7, 1e7))}));
    return out;
}

Object arrayOfPoints(const std::vector<gfx::Point>& points, const gfx::Matrix& m) {
    std::vector<Object> out;
    out.reserve(points.size() * 2);
    for (const gfx::Point& p : points) {
        const gfx::Point q = m.map(p);
        out.push_back(realOf(q.x));
        out.push_back(realOf(q.y));
    }
    return arrayOf(std::move(out));
}

Object arrayOfColour(const std::optional<gfx::Color>& c) { return c ? numbersOf({c->r, c->g, c->b}) : Object(); }

Annotation readOne(Document& doc, const Page& page, const Object& raw, const Object& a) {
    const gfx::Matrix m = page.toTopLeft();
    Annotation out;
    out.id = raw.ref().num;
    const std::string subtype = doc.at(a, "Subtype").text();
    out.type = typeOf(subtype);
    const auto text = [&](const char* key) { return read::textString(doc.at(a, key).text()); };
    out.contents = text("Contents");
    out.author = text("T");
    out.subject = text("Subj");
    out.created = read::isoDate(text("CreationDate"));
    out.modified = read::isoDate(text("M"));
    out.icon = doc.at(a, "Name").text();
    out.hidden = doc.at(a, "F").integer() & (2 | 32);
    out.replyTo = a.dict()["IRT"].ref().num;
    out.opacity = static_cast<float>(std::clamp(doc.at(a, "CA").number(1), 0.0, 1.0));
    if (const std::vector<double> r = doc.numbers(a.dict()["Rect"]); r.size() >= 4) out.box = m.map(rectOf(r));
    const Object style = doc.at(a, "BS");
    const std::vector<double> border = doc.numbers(a.dict()["Border"]);
    out.width = static_cast<float>(std::clamp(style.dict().has("W") ? doc.at(style, "W").number(1) : border.size() >= 3 ? border[2] : 1.0, 0.0, 1000.0));
    bool given = false;
    const gfx::Color c = colourOf(doc, a.dict()["C"], given);
    if (given) out.color = c;
    const gfx::Color inside = colourOf(doc, a.dict()["IC"], given);
    if (given) out.fill = inside;
    if (out.type == "text") {   // its colour is its background's
        const TextLook look = textLook(doc, doc.at(a, "DA").text());
        out.fill = out.color;
        out.color = look.color;
        if (look.size > 0) out.size = look.size;
        out.font = look.font;
    }
    const std::vector<double> quads = doc.numbers(a.dict()["QuadPoints"]);
    for (size_t i = 0; i + 7 < quads.size() && out.boxes.size() < kMost; i += 8) {
        const std::vector<gfx::Point> p = pointsOf({quads.begin() + static_cast<std::ptrdiff_t>(i), quads.begin() + static_cast<std::ptrdiff_t>(i + 8)}, m);
        gfx::Rect box{p[0].x, p[0].y, p[0].x, p[0].y};
        for (const gfx::Point& q : p) box = {std::min(box.left, q.x), std::min(box.top, q.y), std::max(box.right, q.x), std::max(box.bottom, q.y)};
        out.boxes.push_back(box);
    }
    if (out.type == "ink") {
        size_t count = 0;
        for (const Object& stroke : doc.list(a.dict()["InkList"])) {
            out.strokes.push_back(pointsOf(doc.numbers(stroke), m));
            count += out.strokes.back().size() + 1;
            if (count > kMostPoints) break;
        }
    } else if (a.dict().has("Vertices") || a.dict().has("L")) {
        out.strokes.push_back(pointsOf(doc.numbers(a.dict()[a.dict().has("Vertices") ? "Vertices" : "L"]), m));
    }
    if (out.type == "link") {
        const Object action = doc.at(a, "A");
        if (doc.at(action, "S").isName("URI")) out.url = read::textString(doc.at(action, "URI").text());
        else {
            const Object to = read::explicitDestination(doc, a.dict().has("Dest") ? a.dict()["Dest"] : doc.at(action, "S").isName("GoTo") ? action : Object());
            if (!to.isNull()) out.page = to.items()[0].isRef() ? doc.pageOf(to.items()[0].ref()) : to.items()[0].integer(-1);
        }
    }
    return out;
}

Typesetter::Look faceOf(const Annotation& a) {
    Typesetter::Look look;
    if (!a.font.empty()) look.family = a.font;
    look.bold = a.bold;
    look.size = a.size;
    return look;
}

/// The box a text needs from its place: as wide as its longest line, or with
/// `width` that wide and as high as the lines then are.
gfx::Rect roomFor(Document& doc, const Annotation& a, float width) {
    Typesetter type(doc);
    const float in = 2 + a.width;
    const gfx::Point e = type.extent(a.contents, faceOf(a), width > 0 ? std::max(width - 2 * in, 1.0f) : 0);
    return gfx::Rect::xywh(a.box.left, a.box.top, width > 0 ? width : e.x + 1 + 2 * in, e.y + 2 * in);
}

/// Its look, drawn in points from the page's top left.
class Look {
public:
    Look(Document& doc, const Annotation& a) : doc_(doc), a_(a) {}
    std::string code;
    Dict fonts, images;
    gfx::Rect box;   // what it covers

    void ink(const gfx::Color& c, const char* op) {
        write::putNums(code, {c.r, c.g, c.b});
        code += std::string(op) + "\n";
    }
    void pen(float width) { code += write::num(width) + " w 1 J 1 j\n"; }
    bool path(const gfx::Path& p, const char* paint) {
        if (!write::putPath(code, p, {})) return false;
        code += std::string(paint) + "\n";
        return true;
    }

    void draw() {
        const gfx::Color colour = a_.color.value_or(gfx::Color{0, 0, 0, 1});
        const std::string& t = a_.type;
        if (t == "highlight" || t == "underline" || t == "strikeout" || t == "squiggly") marks(colour);
        else if (t == "note") note();
        else if (t == "text") text(colour);
        else if (t == "ink") {
            for (const std::vector<gfx::Point>& s : a_.strokes) reach(s);
            ink(colour, "RG");
            pen(a_.width);
            for (const std::vector<gfx::Point>& s : a_.strokes) path(smooth(s), "S");
            box = box.outset(a_.width / 2, a_.width / 2);
        } else if (t == "line" || t == "polyline" || t == "polygon") {
            reach(a_.strokes[0]);
            gfx::Path p;
            p.addPolygon(a_.strokes[0], t == "polygon");
            outline(p, colour);
            box = box.outset(a_.width, a_.width);
        } else if (t == "rectangle" || t == "ellipse") {
            box = a_.box;
            const float in = std::min({a_.width / 2, box.width() / 2, box.height() / 2});
            const gfx::Rect r = box.outset(-in, -in);
            gfx::Path p;
            if (t == "ellipse") p.addOval(r);
            else p.addRect(r);
            outline(p, colour);
        } else if (t == "stamp") {
            stamp(a_.color.value_or(gfx::Color{0.75f, 0.1f, 0.1f, 1}));
        }
    }

private:
    void reach(const std::vector<gfx::Point>& points) {
        for (const gfx::Point& p : points) {
            if (!begun_) box = {p.x, p.y, p.x, p.y};
            begun_ = true;
            box = {std::min(box.left, p.x), std::min(box.top, p.y), std::max(box.right, p.x), std::max(box.bottom, p.y)};
        }
    }
    /// Through the middles between the points, which are where it bends to.
    static gfx::Path smooth(const std::vector<gfx::Point>& s) {
        gfx::Path p;
        if (s.empty()) return p;
        p.moveTo(s[0]);
        if (s.size() < 3) return p.lineTo(s.back());
        for (size_t i = 1; i + 1 < s.size(); ++i) p.quadTo(s[i], i + 2 < s.size() ? gfx::lerp(s[i], s[i + 1], 0.5f) : s[i + 1]);
        return p;
    }
    void outline(const gfx::Path& p, const gfx::Color& colour) {
        const bool filled = a_.fill && a_.type != "line" && a_.type != "polyline", lined = a_.width > 0;
        if (filled) ink(*a_.fill, "rg");
        if (lined) {
            ink(colour, "RG");
            code += write::num(a_.width) + " w\n";
        }
        if (filled || lined) path(p, filled && lined ? "B" : filled ? "f" : "S");
    }
    void marks(const gfx::Color& colour) {
        const std::string& t = a_.type;
        for (size_t i = 0; i < a_.boxes.size(); ++i) box = i ? box.join(a_.boxes[i]) : a_.boxes[i];
        ink(colour, t == "highlight" ? "rg" : "RG");
        for (const gfx::Rect& r : a_.boxes) {
            const float line = std::clamp(r.height() * 0.06f, 0.5f, 4.0f);
            gfx::Path p;
            if (t == "highlight") {
                p.addRect(r);
                path(p, "f");
                continue;
            }
            code += write::num(line) + " w\n";
            const float y = t == "strikeout" ? r.top + r.height() * 0.58f : r.bottom - line * 1.5f;
            p.moveTo(r.left, y);
            if (t == "squiggly") {
                const float step = std::max(line * 2, 1.0f);
                bool up = true;
                for (float x = r.left + step; x < r.right && p.points().size() < 5000; x += step, up = !up) p.lineTo(x, up ? y - step * 0.8f : y);
            } else {
                p.lineTo(r.right, y);
            }
            path(p, "S");
        }
    }
    void note() {
        box = gfx::Rect::xywh(a_.box.left, a_.box.top, 20, 20);
        ink(a_.color.value_or(gfx::Color{1, 0.82f, 0.25f, 1}), "rg");
        ink({0.25f, 0.2f, 0.05f, 1}, "RG");
        pen(1);
        gfx::Path sheet, lines;
        sheet.addRRect(gfx::RRect::make(box.outset(-1.5f, -1.5f), 3, 3));
        path(sheet, "B");
        for (int i = 0; i < 3; ++i) lines.moveTo(box.left + 5, box.top + 6.5f + static_cast<float>(i) * 3.5f).lineTo(box.right - (i == 2 ? 9.0f : 5.0f), box.top + 6.5f + static_cast<float>(i) * 3.5f);
        path(lines, "S");
    }
    /// A text in `at`, which stands upright there.
    void set(const std::string& words, const Typesetter::Look& look, Typesetter::Area area, const gfx::Rect& at) {
        Typesetter type(doc_);
        area.width = at.width();
        area.height = at.height();
        code += "q 1 0 0 -1 ";
        write::putNums(code, {at.left, at.bottom});
        code += "cm\n" + type.draw(words, look, area, fonts) + "Q\n";
        type.finish();
    }
    Typesetter::Look face(const gfx::Color& colour) const {
        Typesetter::Look look = faceOf(a_);
        look.color = colour;
        return look;
    }
    void text(const gfx::Color& colour) {
        box = a_.box;
        const Typesetter::Look look = face(colour);
        if (box.empty()) box = roomFor(doc_, a_, box.width());
        const float in = a_.width / 2;
        if (a_.fill || a_.width > 0) {
            gfx::Path p;
            p.addRect(box.outset(-in, -in));
            outline(p, colour);
        }
        Typesetter::Area area;
        area.wrap = true;
        area.pad = 2 + a_.width;
        if (!a_.contents.empty()) set(a_.contents, look, area, box);
    }
    void stamp(const gfx::Color& colour) {
        box = a_.box;
        if (!a_.pixels.empty()) {
            images.add("Im0", refOf(addPicture(doc_, a_.pixels.data(), a_.pixelsWide, a_.pixelsHigh)));
            images.settle();
            code += "q ";
            write::putNums(code, {box.width(), 0, 0, -box.height(), box.left, box.bottom});
            code += "cm /Im0 Do Q\n";
            return;
        }
        const float line = std::clamp(box.height() * 0.06f, 0.75f, 4.0f);
        ink(colour, "RG");
        code += write::num(line) + " w\n";
        gfx::Path p;
        const float round = box.height() * 0.15f;
        p.addRRect(gfx::RRect::make(box.outset(-line, -line), round, round));
        path(p, "S");
        Typesetter::Look look = face(colour);
        look.bold = true;
        look.size = 1;
        Typesetter type(doc_);
        const gfx::Point e = type.extent(a_.contents, look);
        look.size = std::min(e.x > 0 ? (box.width() - 6 * line) / e.x : 1.0f, e.y > 0 ? (box.height() - 4 * line) / e.y : 1.0f);
        if (!(look.size > 0.5f)) return;
        Typesetter::Area area;
        area.align = 1;
        set(a_.contents, look, area, box);
    }

    Document& doc_;
    const Annotation& a_;
    bool begun_ = false;
};

void check(const Annotation& a, bool moved) {
    const std::string& t = a.type;
    const auto need = [&](bool good, const char* what) { if (!good) throw Refused{"an annotation of type \"" + t + "\" needs " + what}; };
    if (std::none_of(std::begin(kKinds), std::end(kKinds), [&](const Kind& k) { return t == k.ours; })) {
        std::string all;
        for (const Kind& k : kKinds) all += (all.empty() ? "\"" : ", \"") + std::string(k.ours) + "\"";
        throw Refused{"no annotation is made of type \"" + t + "\": it is one of " + all};
    }
    for (const gfx::Rect& r : a.boxes) need(r.finite() && !r.empty(), "boxes with a width and a height");
    size_t points = 0;
    for (const auto& s : a.strokes) {
        points += s.size();
        for (const gfx::Point& p : s) need(std::isfinite(p.x) && std::isfinite(p.y), "points that are numbers");
    }
    need(points <= kMostPoints, "fewer points");
    need(a.box.finite(), "a box of numbers");
    if (t == "highlight" || t == "underline" || t == "strikeout" || t == "squiggly") need(!a.boxes.empty(), "the boxes of the text it marks");
    else if (t == "ink") need(points > 0, "strokes");
    else if (t == "line") need(a.strokes.size() == 1 && points == 2, "two points");
    else if (t == "polyline") need(a.strokes.size() == 1 && points >= 2, "two points or more");
    else if (t == "polygon") need(a.strokes.size() == 1 && points >= 3, "three points or more");
    else if (t != "note" && t != "text") need(!a.box.empty(), "a box with a width and a height");
    if (t == "stamp") need(moved || !a.contents.empty() || !a.pixels.empty(), "a text or a picture");
    if (t == "link") need(!a.url.empty() || a.page >= 0, "a url or a page");
}

} // namespace

gfx::Rect regrown(Document& doc, const Annotation& was, const Annotation& now) {
    const gfx::Rect full = roomFor(doc, was, 0);
    const bool fitted = std::abs(full.width() - was.box.width()) <= 1 + 0.1f * full.width() && std::abs(full.height() - was.box.height()) <= 0.35f * was.size;
    const gfx::Rect box = roomFor(doc, now, fitted ? 0 : was.box.width());
    return gfx::Rect::xywh(box.left, box.top, box.width(), fitted ? box.height() : std::max(box.height(), was.box.height()));
}

std::vector<Annotation> annotations(Document& doc, int page) {
    const Page p = pageAt(doc, page);
    std::vector<Annotation> out;
    const Object all = doc.at(p.dict, "Annots");
    for (const Object& raw : all.items()) {
        if (out.size() >= kMost || doc.budget.spent()) break;
        const Object a = doc.resolve(raw), kind = doc.at(a, "Subtype");
        if (a.isDict() && !kind.isName("Popup") && !kind.isName("Widget")) out.push_back(readOne(doc, p, raw, a));
    }
    return out;
}

int annotate(Document& doc, int page, const Annotation& a, bool moved) {
    check(a, moved && a.id);
    const Page p = pageAt(doc, page);
    if (!p.ref.num) throw Refused{"the page is not an object of the file"};
    const int target = a.page;
    if (target >= static_cast<int>(doc.pages().size())) throw Refused{"there is no page " + std::to_string(target + 1)};
    const Object given = doc.at(p.dict, "Annots");
    std::vector<Object> all = given.items();
    Object old;
    if (a.id) {
        for (const Object& raw : all) if (raw.ref().num == a.id) old = doc.resolve(raw);
        if (!old.isDict() || doc.at(old, "Subtype").isName("Widget")) throw Refused{"there is no annotation " + std::to_string(a.id) + " on the page"};
    }
    if (a.replyTo && std::none_of(all.begin(), all.end(), [&](const Object& o) { return o.ref().num == a.replyTo; }))
        throw Refused{"there is no annotation " + std::to_string(a.replyTo) + " on the page to reply to"};

    const gfx::Matrix toPage = p.toTopLeft().inverse();
    const bool link = a.type == "link", text = a.type == "text", kept = moved && !old.isNull() && old.dict().has("AP");
    Look look(doc, a);
    if (link) look.box = a.box;
    else look.draw();
    if (kept && !a.box.empty() && a.strokes.empty() && a.boxes.empty()) look.box = a.box;
    const gfx::Rect r = toPage.map(look.box);
    const Object rect = numbersOf({r.left, r.top, r.right, r.bottom});

    Object appearance = kept ? old.dict()["AP"] : Object();
    if (!link && !kept) {
        std::string code = "q ";
        write::putMatrix(code, toPage);
        code += "cm /G0 gs\n" + look.code + "Q\n";
        const Object state = dictOf({{"ca", realOf(a.opacity)}, {"CA", realOf(a.opacity)}, {"BM", a.type == "highlight" ? nameOf("Multiply") : Object()}});
        const Object resources = dictOf({{"ExtGState", dictOf({{"G0", state}})},
                                         {"Font", look.fonts.empty() ? Object() : Object::ofDict(look.fonts)},
                                         {"XObject", look.images.empty() ? Object() : Object::ofDict(look.images)}});
        const Dict form = with(Dict(), {{"Type", nameOf("XObject")}, {"Subtype", nameOf("Form")}, {"BBox", rect}, {"Resources", resources}});
        appearance = dictOf({{"N", refOf(doc.add(streamOf(form, code)))}});
    }

    Object quads, inkList, vertices, line, action, place;
    if (!a.boxes.empty()) {
        std::vector<gfx::Point> corners;
        for (const gfx::Rect& b : a.boxes) for (const gfx::Point& c : {gfx::Point{b.left, b.top}, gfx::Point{b.right, b.top}, gfx::Point{b.left, b.bottom}, gfx::Point{b.right, b.bottom}}) corners.push_back(c);
        quads = arrayOfPoints(corners, toPage);
    }
    if (a.type == "ink") {
        std::vector<Object> strokes;
        for (const auto& s : a.strokes) if (!s.empty()) strokes.push_back(arrayOfPoints(s, toPage));
        inkList = arrayOf(std::move(strokes));
    } else if (!a.strokes.empty()) {
        (a.type == "line" ? line : vertices) = arrayOfPoints(a.strokes[0], toPage);
    }
    if (link && !a.url.empty()) action = dictOf({{"S", nameOf("URI")}, {"URI", textOf(a.url)}});
    else if (link) place = arrayOf({refOf(doc.pages()[static_cast<size_t>(target)].ref.num), nameOf("XYZ"), Object(), Object(), Object()});

    std::string appearanceOfText;
    if (text) {
        const gfx::Color c = a.color.value_or(gfx::Color{0, 0, 0, 1});
        appearanceOfText = "/Helv " + write::num(a.size) + " Tf ";
        write::putNums(appearanceOfText, {c.r, c.g, c.b});
        appearanceOfText += "rg";
    }
    std::string subtype;
    for (const Kind& k : kKinds) if (a.type == k.ours) subtype = k.theirs;
    const Object when = now(), none;
    Object made = withKeys(old, {{"Type", nameOf("Annot")}, {"Subtype", nameOf(subtype)}, {"Rect", rect}, {"P", refOf(p.ref.num)}, {"M", when},
                                 {"F", intOf(a.hidden ? 2 : 4)}, {"AP", appearance}, {"AS", none}, {"RC", none}, {"RD", none}, {"AC", none},
                                 {"QuadPoints", quads}, {"InkList", inkList}, {"Vertices", vertices}, {"L", line}, {"A", action}, {"Dest", place},
                                 {"Contents", a.contents.empty() ? none : textOf(a.contents)}, {"T", a.author.empty() ? none : textOf(a.author)},
                                 {"Subj", a.subject.empty() ? none : textOf(a.subject)}, {"IRT", a.replyTo ? refOf(a.replyTo) : none},
                                 {"C", arrayOfColour(text ? a.fill : a.color)}, {"IC", text ? none : arrayOfColour(a.fill)},
                                 {"CA", a.opacity < 1 ? realOf(a.opacity) : none}, {"DA", text ? bytesOf(appearanceOfText) : none}, {"DS", none},
                                 {"Border", link ? numbersOf({0, 0, 0}) : none}, {"BS", link ? none : dictOf({{"W", realOf(a.width)}})}});
    if (a.type == "note") made = withKeys(made, {{"Name", nameOf(a.icon.empty() ? "Comment" : a.icon)}});
    if (!made.dict().has("CreationDate")) made = withKeys(made, {{"CreationDate", when}});
    if (a.id) {
        doc.put(a.id, std::move(made));
        return a.id;
    }
    const int num = doc.add(std::move(made));
    all.push_back(refOf(num));
    setPage(doc, p, {{"Annots", arrayOf(std::move(all))}});
    return num;
}

void removeAnnotation(Document& doc, int page, int id) {
    const Page p = pageAt(doc, page);
    const Object given = doc.at(p.dict, "Annots");
    bool found = false;
    std::vector<Object> left;
    std::vector<int> gone{id};
    const auto among = [&](int num) { return num && std::find(gone.begin(), gone.end(), num) != gone.end(); };
    // Answers to it, and to those, go with it; so do the windows of all of them.
    for (bool more = id != 0; more;) {
        more = false;
        for (const Object& raw : given.items()) {
            const int num = raw.ref().num;
            const Object a = num ? doc.resolve(raw) : Object();
            if (num == id && a.isDict() && !doc.at(a, "Subtype").isName("Widget")) found = true;
            if (num && !among(num) && (among(a.dict()["IRT"].ref().num) || (doc.at(a, "Subtype").isName("Popup") && among(a.dict()["Parent"].ref().num)))) {
                gone.push_back(num);
                more = true;
            }
        }
        if (!found) break;
    }
    if (!found) throw Refused{"there is no annotation " + std::to_string(id) + " on the page"};
    for (const Object& raw : given.items()) if (!among(raw.ref().num)) left.push_back(raw);
    setPage(doc, p, {{"Annots", left.empty() ? Object() : arrayOf(std::move(left))}});
    for (const int num : gone) doc.put(num, Object());
}

// ---- Pictures --------------------------------------------------------------

namespace {

/// Rows of whole bytes, each less the pixel before it, which packs better.
Object pictureStream(Dict d, std::string rows, int width, int channels, bool bits) {
    if (!bits) {
        const size_t n = static_cast<size_t>(channels), stride = static_cast<size_t>(width) * n;
        for (size_t row = 0; row + stride <= rows.size(); row += stride)
            for (size_t i = stride; i-- > n;) rows[row + i] = static_cast<char>(rows[row + i] - rows[row + i - n]);
        d = with(std::move(d), {{"DecodeParms", dictOf({{"Predictor", intOf(2)}, {"Colors", intOf(channels)}, {"Columns", intOf(width)}})}});
    }
    const std::string packed = write::deflate(rows);
    read::StreamBody b;
    b.own = std::make_shared<const read::Bytes>(packed.begin(), packed.end());
    b.data = b.own->data();
    b.size = b.own->size();
    b.dict = with(std::move(d), {{"Filter", nameOf("FlateDecode")}, {"Length", intOf(static_cast<int64_t>(b.size))}});
    return Object::ofStream(std::move(b));
}

} // namespace

int addPicture(Document& doc, const uint8_t* rgba, int width, int height, bool lossy) {
    const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
    if (width < 1 || height < 1) throw Refused{"a picture has no pixels"};
    bool grey = true, twoTone = true, clear = false;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t* p = rgba + 4 * i;
        grey = grey && p[0] == p[1] && p[1] == p[2];
        twoTone = twoTone && (p[0] == 0 || p[0] == 255);
        clear = clear || p[3] != 255;
    }
    const auto head = [&](const char* space, int bits) {
        return with(Dict(), {{"Type", nameOf("XObject")}, {"Subtype", nameOf("Image")}, {"Width", intOf(width)}, {"Height", intOf(height)},
                             {"ColorSpace", nameOf(space)}, {"BitsPerComponent", intOf(bits)}});
    };
    Object mask;
    if (clear) {
        std::string alpha(count, '\0');
        for (size_t i = 0; i < count; ++i) alpha[i] = static_cast<char>(rgba[4 * i + 3]);
        mask = refOf(doc.add(pictureStream(head("DeviceGray", 8), std::move(alpha), width, 1, false)));
    }
    Object made;
    if (grey && twoTone) {
        const size_t stride = (static_cast<size_t>(width) + 7) / 8;
        std::string rows(stride * static_cast<size_t>(height), '\0');
        for (size_t y = 0; y < static_cast<size_t>(height); ++y)
            for (size_t x = 0; x < static_cast<size_t>(width); ++x)
                if (rgba[4 * (y * static_cast<size_t>(width) + x)]) rows[y * stride + x / 8] = static_cast<char>(rows[y * stride + x / 8] | 0x80 >> (x & 7));
        made = pictureStream(head("DeviceGray", 1), std::move(rows), width, 1, true);
    } else {
        const size_t n = grey ? 1 : 3;
        std::string rows(count * n, '\0');
        for (size_t i = 0; i < count; ++i) for (size_t k = 0; k < n; ++k) rows[i * n + k] = static_cast<char>(rgba[4 * i + k]);
        const Dict d = head(grey ? "DeviceGray" : "DeviceRGB", 8);
        std::vector<uint8_t> file;
        if (lossy && broimage::encode_jpeg_memory(file, reinterpret_cast<const uint8_t*>(rows.data()), width, height, static_cast<int>(n), 92) && !file.empty()) {
            read::StreamBody b;
            b.own = std::make_shared<const read::Bytes>(std::move(file));
            b.data = b.own->data();
            b.size = b.own->size();
            b.dict = with(d, {{"Filter", nameOf("DCTDecode")}, {"Length", intOf(static_cast<int64_t>(b.size))}});
            made = Object::ofStream(std::move(b));
        } else {
            made = pictureStream(d, std::move(rows), width, static_cast<int>(n), false);
        }
    }
    if (clear) {
        read::StreamBody b = *made.stream();
        b.dict = with(b.dict, {{"SMask", mask}});
        made = Object::ofStream(std::move(b));
    }
    return doc.add(std::move(made));
}

} // namespace bro::pdf::edit
