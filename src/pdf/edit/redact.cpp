#include "pdf/edit/redact.h"

#include "pdf/edit/annotations.h"
#include "pdf/edit/cutter.h"
#include "pdf/edit/pages.h"
#include "pdf/write/content.h"
#include "pdf/write/doc.h"

#include <algorithm>
#include <set>
#include <string>

namespace bro::pdf::edit {

namespace {

read::Bytes contentsOf(Document& doc, const Page& page) {
    const Object c = doc.at(page.dict, "Contents");
    if (c.isStream()) return doc.bytes(c);
    read::Bytes all;
    for (const Object& part : doc.list(c)) {
        const read::Bytes b = doc.bytes(part);
        all.insert(all.end(), b.begin(), b.end());
        all.push_back('\n');
    }
    return all;
}

/// Other pages can have in their resources what they do not draw, and it would
/// stay in the file for that: those get resources without it.
void forget(Document& doc, int page, const std::set<int>& objects) {
    const std::vector<Page> pages = doc.pages();   // a copy: setPage changes the list
    for (size_t i = 0; i < pages.size(); ++i) {
        if (static_cast<int>(i) == page) continue;
        const Object all = doc.at(pages[i].resources, "XObject");
        std::set<std::string> names;
        for (const auto& [name, o] : all.dict().entries()) if (o.isRef() && objects.count(o.ref().num)) names.insert(name);
        if (names.empty()) continue;
        const read::Bytes code = contentsOf(doc, pages[i]);
        if (doc.budget.spent()) throw Refused{"it takes too long, or too much memory"};
        read::Parser in(code.data(), code.size(), 0, false);
        std::string last;
        for (Object o = in.next(); o.kind() != Object::Kind::End && !names.empty(); o = in.next()) {
            if (o.isName()) last = o.text();
            else if (o.isKeyword("Do")) names.erase(last);
        }
        if (names.empty()) continue;
        Dict left;
        for (const auto& [name, o] : all.dict().entries()) if (!names.count(name)) left.add(name, o);
        left.settle();
        setPage(doc, pages[i], {{"Resources", withKeys(pages[i].resources, {{"XObject", Object::ofDict(std::move(left))}})}});
    }
}

/// The widgets of the field that this one is of: they show the same value.
void sameField(Document& doc, int widget, std::set<int>& out) {
    out.insert(widget);
    const Object w = doc.load({widget, 0}), kind = doc.resolve(inherited(doc, w, "FT"));
    if (kind.isName("Btn") || w.dict().has("T")) return;
    const Object parent = doc.at(w, "Parent"), kids = doc.at(parent, "Kids");
    for (const Object& k : kids.items()) if (k.isRef() && !doc.resolve(k).dict().has("T")) out.insert(k.ref().num);
}

int removeAnnotations(Document& doc, int page, const std::vector<gfx::Rect>& boxes) {
    int count = 0;
    std::vector<int> marks;
    std::set<int> widgets;
    {
        const Page p = doc.pages()[static_cast<size_t>(page)];
        const Object given = doc.at(p.dict, "Annots");
        const gfx::Matrix m = p.toTopLeft();
        std::vector<Object> left;
        for (const Object& raw : given.items()) {
            const Object a = doc.resolve(raw);
            const std::vector<double> r = doc.numbers(a.dict()["Rect"]);
            bool under = false;
            if (r.size() >= 4 && !doc.at(a, "Subtype").isName("Popup")) {
                const gfx::Rect at = m.map(gfx::Rect{static_cast<float>(r[0]), static_cast<float>(r[1]), static_cast<float>(r[2]), static_cast<float>(r[3])}.sorted());
                for (const gfx::Rect& b : boxes) {
                    const gfx::Rect both = at.intersect(b);
                    // One that only touches it, as the field beside another does, stays.
                    under = under || (both.width() >= std::min(0.5f, at.width()) && both.height() >= std::min(0.5f, at.height()));
                }
            }
            if (under && raw.isRef()) {
                if (doc.at(a, "Subtype").isName("Widget")) sameField(doc, raw.ref().num, widgets);
                else marks.push_back(raw.ref().num);
            }
            if (!under || raw.isRef()) left.push_back(raw);
            else ++count;
        }
        if (left.size() != given.items().size()) setPage(doc, p, {{"Annots", arrayOf(std::move(left))}});
    }
    for (const int id : marks) {
        if (doc.load({id, 0}).isNull()) continue;   // gone with the one it answered
        removeAnnotation(doc, page, id);
        ++count;
    }
    if (widgets.empty()) return count;
    count += static_cast<int>(widgets.size());
    dropWidgets(doc, {widgets.begin(), widgets.end()});
    if (const Object form = formOf(doc); form.dict().has("XFA")) setForm(doc, withKeys(form, {{"XFA", {}}}));   // it has the values too
    const std::vector<Page> pages = doc.pages();
    for (const Page& p : pages) {
        const Object given = doc.at(p.dict, "Annots");
        std::vector<Object> left;
        for (const Object& raw : given.items()) if (!raw.isRef() || !widgets.count(raw.ref().num)) left.push_back(raw);
        if (left.size() != given.items().size()) setPage(doc, p, {{"Annots", arrayOf(std::move(left))}});
    }
    for (const int num : widgets) doc.put(num, Object());
    return count;
}

} // namespace

Removed redact(Document& doc, int page, const std::vector<gfx::Rect>& given, const std::optional<gfx::Color>& cover) {
    if (page < 0 || static_cast<size_t>(page) >= doc.pages().size()) throw Refused{"there is no page " + std::to_string(page + 1)};
    std::vector<gfx::Rect> boxes;
    for (const gfx::Rect& b : given) {
        if (!b.finite() || b.empty()) throw Refused{"an area to redact has a width and a height"};
        boxes.push_back(b);
    }
    if (boxes.empty()) throw Refused{"there is no area to redact"};

    // The new contents, before anything of the page is touched.
    const Page p = doc.pages()[static_cast<size_t>(page)];
    const gfx::Matrix toPoints = p.toTopLeft();
    Cutter cutter(doc, toPoints.map(p.box), boxes);
    Cutter::State state;
    state.ctm = toPoints;
    Cutter::Cut cut = cutter.contents(contentsOf(doc, p), p.resources, state);
    if (doc.budget.spent()) throw Refused{"it takes too long, or too much memory"};
    std::string code = "q\n" + cut.code + "Q\n";
    if (cover) {
        code += "q ";
        write::putMatrix(code, toPoints.inverse());
        code += "cm ";
        write::putNums(code, {cover->r, cover->g, cover->b});
        code += "rg\n";
        for (const gfx::Rect& b : boxes) {
            write::putNums(code, {b.left, b.top, b.width(), b.height()});
            code += "re f\n";
        }
        code += "Q\n";
    }

    // Every page with its resources its own: what is only a node's would stay.
    std::vector<int> all(doc.pages().size());
    for (size_t i = 0; i < all.size(); ++i) all[i] = static_cast<int>(i);
    arrange(doc, all);
    forget(doc, page, cutter.replaced);
    const int contents = doc.add(streamOf(Dict(), code));
    setPage(doc, Page(doc.pages()[static_cast<size_t>(page)]), {{"Contents", refOf(contents)}, {"Resources", cut.changed ? cut.resources : p.resources},
                                                                {"Thumb", {}}, {"PieceInfo", {}}, {"Metadata", {}}, {"LastModified", {}}});
    Removed out = cutter.removed;
    out.annotations = removeAnnotations(doc, page, boxes);
    return out;
}

} // namespace bro::pdf::edit
