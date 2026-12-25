// Annotations and form fields.

#include "pdf/check/checker.h"

#include <algorithm>
#include <initializer_list>

namespace bro::pdf::check {

namespace {

bool oneOf(const std::string& s, std::initializer_list<std::string_view> all) {
    return std::find(all.begin(), all.end(), std::string_view(s)) != all.end();
}

} // namespace

void Checker::annotations(int page) {
    const read::Page p = doc_.pages()[static_cast<size_t>(page)];
    const Object annots = at(p.dict, "Annots");
    if (annots.items().empty()) return;
    if (!at(p.dict, "Tabs").isName("S")) fail(R::TabOrder, {}, p.ref.num, page);

    for (const Object& raw : annots.items()) {
        if (doc_.budget.spent()) return;
        const Object a = doc_.resolve(raw);
        if (!a.isDict()) continue;
        const int num = raw.ref().num;
        const std::string kind = at(a, "Subtype").text();
        if (!oneOf(kind, {"Text", "Link", "FreeText", "Line", "Square", "Circle", "Polygon", "PolyLine", "Highlight", "Underline", "Squiggly",
                          "StrikeOut", "Stamp", "Caret", "Ink", "Popup", "FileAttachment", "Widget", "PrinterMark", "TrapNet", "Watermark",
                          "Redact"}))
            fail(R::AnnotationKind, kind, num, page);

        // Invisible 1, Hidden 2, Print 4, NoZoom 8, NoRotate 16, NoView 32, ToggleNoView 256.
        const int flags = at(a, "F").integer();
        if (kind != "Popup") {
            if (!a.dict().has("F")) fail(R::AnnotationFlags, kind + " has none", num, page);
            else if (!(flags & 4) || flags & (1 | 2 | 32 | 256)) fail(R::AnnotationFlags, kind, num, page);
            else if (kind == "Text" && (flags & 24) != 24) fail(R::AnnotationFlags, "Text turns or grows with the page", num, page);
        }

        const std::vector<double> r = doc_.numbers(a.dict()["Rect"]);
        const bool empty = r.size() < 4 || (r[0] == r[2] && r[1] == r[3]);
        const Object looks = at(a, "AP"), look = at(looks, "N");
        if (!looks.isDict()) {
            if (!empty && !oneOf(kind, {"Popup", "Link"})) fail(R::AnnotationLook, kind + " has no AP", num, page);
        } else {
            if (looks.dict().entries().size() != 1 || look.isNull()) fail(R::AnnotationLook, kind + " looks otherwise when it is pointed at", num, page);
            const bool states = kind == "Widget" && at(a, "FT").isName("Btn");
            const bool inherited = kind == "Widget" && !a.dict().has("FT") && at(at(a, "Parent"), "FT").isName("Btn");
            if (states || inherited ? !look.isDict() : !look.isStream()) fail(R::AnnotationLook, kind, num, page);
        }
        Frame frame;
        frame.resources = p.resources;
        frame.page = page;
        frame.stream = p.ref.num;
        if (look.isStream()) form(looks.dict()["N"], frame, Paint{}, Cover::Real);
        else
            for (const auto& [state, stream] : look.dict().entries())
                if (doc_.resolve(stream).isStream()) form(stream, frame, Paint{}, Cover::Real);

        if (kind == "TrapNet") fail(R::TrapNet, {}, num, page);
        if (flags & 2 || oneOf(kind, {"Popup", "PrinterMark", "TrapNet"})) continue;
        const auto in = objectsIn_.find(num);
        const int element = in == objectsIn_.end() ? -1 : in->second;
        const bool said = element >= 0 && !at(elements_[static_cast<size_t>(element)].dict, "Alt").text().empty();
        const bool contents = !at(a, "Contents").text().empty();
        if (kind == "Widget") {
            if (!isIn(element, "Form")) fail(R::WidgetTagged, {}, num, page);
            Object field = a;
            for (int i = 0; i < 16 && at(field, "TU").text().empty() && field.dict().has("Parent"); ++i) field = at(field, "Parent");
            if (!said && at(field, "TU").text().empty()) fail(R::FieldName, read::textString(at(field, "T").text()), num, page);
        } else if (kind == "Link") {
            if (!isIn(element, "Link")) fail(R::LinkTagged, {}, num, page);
            if (!contents) fail(R::LinkText, {}, num, page);
        } else {
            if (element < 0) fail(R::AnnotationTagged, kind, num, page);
            if (!contents && !said) fail(R::AnnotationText, kind, num, page);
        }
    }
}

void Checker::fields() {
    const Object acro = at(doc_.catalog(), "AcroForm");
    if (!acro.isDict()) return;
    if (at(acro, "NeedAppearances").boolean()) fail(R::FieldLook);
    if (acro.dict().has("XFA")) fail(R::Xfa);
    std::vector<Object> next;
    const Object top = at(acro, "Fields");
    for (const Object& f : top.items()) next.push_back(f);
    std::set<int> seen;
    while (!next.empty() && !doc_.budget.spent()) {
        const Object raw = std::move(next.back());
        next.pop_back();
        if (raw.isRef() && !seen.insert(raw.ref().num).second) continue;
        const Object f = doc_.resolve(raw);
        if (!f.isDict() || next.size() > 1'000'000) continue;
        if (f.dict().has("AA") || (at(f, "Subtype").isName("Widget") && f.dict().has("A"))) fail(R::FieldActions, read::textString(at(f, "T").text()), raw.ref().num);
        const Object kids = at(f, "Kids");
        for (const Object& k : kids.items()) next.push_back(k);
    }
}

} // namespace bro::pdf::check
