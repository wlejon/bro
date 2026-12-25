#include "pdf/edit/pages.h"

#include "pdf/read/info.h"
#include "pdf/write/doc.h"

#include <algorithm>
#include <functional>
#include <unordered_set>

namespace bro::pdf::edit {

namespace {

constexpr size_t kMost = 50'000;

// ---- Bookmarks -------------------------------------------------------------

struct Bookmark {
    Object item;                  // without what ties it to the others
    int num = 0;                  // of the object it was, in the document it is to be in
    std::vector<Bookmark> kids;
};

/// The bookmarks whose places `keep` maps to an array; those left with nothing
/// below them and nowhere to go are left out.
std::vector<Bookmark> bookmarks(Document& doc, const Object& first, const std::function<Object(const Object&)>& keep, bool numbers,
                                std::unordered_set<int>& seen, int depth = 0) {
    std::vector<Bookmark> out;
    for (Object raw = first; raw.isRef() && depth < 64 && seen.size() < kMost;) {
        if (!seen.insert(raw.ref().num).second) break;
        const Object o = doc.resolve(raw);
        if (!o.isDict()) break;
        Bookmark b;
        b.num = numbers ? raw.ref().num : 0;
        b.kids = bookmarks(doc, o.dict()["First"], keep, numbers, seen, depth + 1);
        const Object action = doc.at(o, "A");
        const Object place = o.dict().has("Dest") ? read::explicitDestination(doc, o.dict()["Dest"])
                             : doc.at(action, "S").isName("GoTo") ? read::explicitDestination(doc, action) : Object();
        const bool inside = !place.isNull();
        const Object kept = inside ? keep(place) : Object();
        if (!inside || !kept.isNull() || !b.kids.empty()) {
            b.item = withKeys(o, {{"First", {}}, {"Last", {}}, {"Next", {}}, {"Prev", {}}, {"Parent", {}}, {"SE", {}}});
            if (inside) b.item = withKeys(b.item, {{"A", {}}, {"Dest", kept}});
            else if (!numbers) b.item = withKeys(b.item, {{"A", doc.whole(o.dict()["A"])}, {"Dest", {}}});
            out.push_back(std::move(b));
        }
        raw = o.dict()["Next"];
    }
    return out;
}

void writeLevel(Document& doc, std::vector<Bookmark>& all, int parent) {
    for (Bookmark& b : all) if (!b.num) b.num = doc.fresh();
    for (size_t i = 0; i < all.size(); ++i) {
        Bookmark& b = all[i];
        writeLevel(doc, b.kids, b.num);
        const int open = doc.at(b.item, "Count").integer() >= 0 ? 1 : -1;
        const Object none;
        doc.put(b.num, withKeys(b.item, {{"Parent", refOf(parent)},
                                         {"Prev", i ? refOf(all[i - 1].num) : none},
                                         {"Next", i + 1 < all.size() ? refOf(all[i + 1].num) : none},
                                         {"First", b.kids.empty() ? none : refOf(b.kids.front().num)},
                                         {"Last", b.kids.empty() ? none : refOf(b.kids.back().num)},
                                         {"Count", b.kids.empty() ? none : intOf(open * static_cast<int64_t>(b.kids.size()))}}));
    }
}

void writeBookmarks(Document& doc, std::vector<Bookmark>& all) {
    if (all.empty()) {
        if (doc.catalog().dict().has("Outlines")) setCatalog(doc, {{"Outlines", {}}});
        return;
    }
    int root = doc.catalog().dict()["Outlines"].ref().num;
    if (!root) {
        root = doc.fresh();
        setCatalog(doc, {{"Outlines", refOf(root)}});
    }
    writeLevel(doc, all, root);
    doc.put(root, dictOf({{"Type", nameOf("Outlines")}, {"First", refOf(all.front().num)}, {"Last", refOf(all.back().num)},
                          {"Count", intOf(static_cast<int64_t>(all.size()))}}));
}

Object firstBookmark(Document& doc) { return doc.at(doc.catalog(), "Outlines").dict()["First"]; }

// ---- The tree of pages -----------------------------------------------------

/// The page's dictionary with all that it had from the nodes above it.
Dict standing(Document& doc, const Page& p) {
    Dict d = p.dict.dict();
    for (const char* key : {"Resources", "MediaBox", "CropBox", "Rotate"})
        if (!d.has(key)) d = with(std::move(d), {{key, inherited(doc, p.dict, key)}});
    if (!d.has("MediaBox")) d = with(std::move(d), {{"MediaBox", numbersOf({p.box.left, p.box.top, p.box.right, p.box.bottom})}});
    if (!d.has("Resources")) d = with(std::move(d), {{"Resources", dictOf({})}});
    return with(std::move(d), {{"Type", nameOf("Page")}, {"Parent", {}}});
}

int treeNumber(Document& doc) {
    if (const int num = doc.catalog().dict()["Pages"].ref().num) return num;
    const int num = doc.fresh();
    setCatalog(doc, {{"Pages", refOf(num)}});
    return num;
}

void writeTree(Document& doc, const std::vector<int>& pages) {
    const int tree = treeNumber(doc);
    std::vector<Object> kids;
    for (const int num : pages) {
        kids.push_back(refOf(num));
        doc.put(num, withKeys(doc.load({num, 0}), {{"Parent", refOf(tree)}}));
    }
    doc.put(tree, dictOf({{"Type", nameOf("Pages")}, {"Kids", arrayOf(std::move(kids))}, {"Count", intOf(static_cast<int64_t>(pages.size()))}}));
}

/// Each page's label by itself; `labels` has "" for one that goes by its place.
void writeLabels(Document& doc, const std::vector<std::string>& labels) {
    std::vector<Object> all;
    for (size_t i = 0; i < labels.size(); ++i) {
        const int64_t n = static_cast<int64_t>(i);
        all.push_back(intOf(n));
        all.push_back(labels[i].empty() ? dictOf({{"S", nameOf("D")}, {"St", intOf(n + 1)}}) : dictOf({{"P", textOf(labels[i])}}));
    }
    setCatalog(doc, {{"PageLabels", dictOf({{"Nums", arrayOf(std::move(all))}})}});
}

std::vector<std::string> labelsOf(Document& doc) {
    std::vector<std::string> out(doc.pages().size());
    for (size_t i = 0; i < out.size(); ++i) out[i] = read::pageLabel(doc, static_cast<int>(i));
    return out;
}

std::vector<int> widgetsOf(Document& doc, const Page& p) {
    std::vector<int> out;
    const Object annots = doc.at(p.dict, "Annots");
    for (const Object& a : annots.items()) if (a.isRef() && doc.at(doc.resolve(a), "Subtype").isName("Widget")) out.push_back(a.ref().num);
    return out;
}

/// False when nothing is left of the field.
bool pruned(Document& doc, const Object& raw, const std::unordered_set<int>& gone, std::unordered_set<int>& seen, int depth) {
    if (!raw.isRef() || depth > 32 || !seen.insert(raw.ref().num).second) return true;
    if (gone.count(raw.ref().num)) return false;
    const Object field = doc.resolve(raw), kids = doc.at(field, "Kids");
    if (kids.items().empty()) return true;
    std::vector<Object> left;
    for (const Object& k : kids.items()) if (pruned(doc, k, gone, seen, depth + 1)) left.push_back(k);
    if (left.size() == kids.items().size()) return true;
    if (left.empty()) return false;
    doc.put(raw.ref().num, withKeys(field, {{"Kids", arrayOf(std::move(left))}}));
    return true;
}

} // namespace

void dropWidgets(Document& doc, const std::vector<int>& widgets) {
    const Object form = formOf(doc);
    if (widgets.empty() || !form.isDict()) return;
    const std::unordered_set<int> gone(widgets.begin(), widgets.end());
    std::unordered_set<int> seen;
    const Object all = doc.at(form, "Fields");
    std::vector<Object> left;
    for (const Object& f : all.items()) if (pruned(doc, f, gone, seen, 0)) left.push_back(f);
    if (left.size() != all.items().size()) setForm(doc, withKeys(form, {{"Fields", arrayOf(std::move(left))}, {"CO", {}}}));
}

void arrange(Document& doc, const std::vector<int>& order) {
    const std::vector<Page> old = doc.pages();   // a copy: the list changes
    if (order.empty() && !old.empty()) throw Refused{"a document has at least one page"};
    for (const int i : order) if (i < 0 || static_cast<size_t>(i) >= old.size()) throw Refused{"there is no page " + std::to_string(i + 1)};
    const bool labelled = doc.catalog().dict().has("PageLabels");
    const std::vector<std::string> before = labelled ? labelsOf(doc) : std::vector<std::string>();

    std::vector<int> numbers;
    std::vector<std::string> labels;
    std::vector<std::pair<int, Object>> made;
    std::vector<bool> used(old.size(), false);
    for (const int i : order) {
        const Page& p = old[static_cast<size_t>(i)];
        Dict d = standing(doc, p);
        const bool again = used[static_cast<size_t>(i)];
        const int num = again || !p.ref.num ? doc.fresh() : p.ref.num;
        if (again) {   // its annotations are its own; a field is in one place
            std::vector<Object> annots;
            const Object all = doc.at(d, "Annots");
            for (const Object& raw : all.items()) {
                const Object a = doc.resolve(raw), kind = doc.at(a, "Subtype");
                if (a.isDict() && !kind.isName("Widget") && !kind.isName("Popup"))
                    annots.push_back(refOf(doc.add(withKeys(a, {{"P", refOf(num)}, {"Popup", {}}, {"IRT", {}}, {"NM", {}}}))));
            }
            d = with(std::move(d), {{"Annots", arrayOf(std::move(annots))}, {"StructParents", {}}, {"B", {}}});
        }
        used[static_cast<size_t>(i)] = true;
        numbers.push_back(num);
        made.emplace_back(num, Object::ofDict(std::move(d)));
        if (labelled) labels.push_back(before[static_cast<size_t>(i)]);
        if (doc.budget.spent()) throw Refused{"it takes too long, or too much memory"};
    }
    std::unordered_set<int> gone;
    std::vector<int> widgets;
    for (size_t i = 0; i < old.size(); ++i) {
        if (used[i]) continue;
        gone.insert(old[i].ref.num);
        const std::vector<int> w = widgetsOf(doc, old[i]);
        widgets.insert(widgets.end(), w.begin(), w.end());
    }
    for (auto& [num, page] : made) doc.put(num, std::move(page));
    writeTree(doc, numbers);
    if (labelled) writeLabels(doc, labels);
    if (gone.empty()) return;
    dropWidgets(doc, widgets);
    std::unordered_set<int> seen;
    std::vector<Bookmark> marks = bookmarks(doc, firstBookmark(doc), [&](const Object& place) { return gone.count(place.items()[0].ref().num) ? Object() : place; }, true, seen);
    writeBookmarks(doc, marks);
}

void insert(Document& to, Document& from, const std::vector<int>& pages, int at) {
    const std::vector<Page> source = from.pages();
    for (const int i : pages) if (i < 0 || static_cast<size_t>(i) >= source.size()) throw Refused{"there is no page " + std::to_string(i + 1)};
    const bool labelled = to.catalog().dict().has("PageLabels") || from.catalog().dict().has("PageLabels");
    std::vector<std::string> labels = labelsOf(to);
    const std::vector<std::string> theirs = labelsOf(from);

    // The tree flat, and every page a number of its own.
    std::vector<int> all(to.pages().size());
    for (size_t i = 0; i < all.size(); ++i) all[i] = static_cast<int>(i);
    arrange(to, all);
    std::vector<int> numbers;
    for (const Page& p : to.pages()) numbers.push_back(p.ref.num);
    const std::ptrdiff_t place = std::clamp<std::ptrdiff_t>(at, 0, static_cast<std::ptrdiff_t>(numbers.size()));

    Importer importer(from, to);
    std::vector<int> made;
    std::unordered_set<int> taken;
    for (const int i : pages) {
        const int num = to.fresh();
        made.push_back(num);
        importer.pages.try_emplace(source[static_cast<size_t>(i)].ref.num, num);
        taken.insert(i);
    }
    std::unordered_set<int> done;
    for (size_t k = 0; k < pages.size(); ++k) {
        const Page& p = source[static_cast<size_t>(pages[k])];
        const bool again = !done.insert(pages[k]).second;
        std::vector<Object> annots;
        const Object given = from.at(p.dict, "Annots");
        for (const Object& raw : given.items()) {
            const Object a = from.resolve(raw), kind = from.at(a, "Subtype");
            if (!a.isDict() || (again && (kind.isName("Widget") || kind.isName("Popup")))) continue;
            if (!kind.isName("Link")) {
                annots.push_back(again ? withKeys(a, {{"P", {}}, {"Popup", {}}, {"IRT", {}}}) : raw);
                continue;
            }
            // Names for places are of the other document: the places themselves go along.
            const Object action = from.at(a, "A");
            const Object target = a.dict().has("Dest") ? read::explicitDestination(from, a.dict()["Dest"])
                                  : from.at(action, "S").isName("GoTo") ? read::explicitDestination(from, action) : Object();
            if (target.isNull()) annots.push_back(raw);
            else if (importer.pages.count(target.items()[0].ref().num)) annots.push_back(withKeys(a, {{"A", {}}, {"Dest", target}, {"P", {}}}));
        }
        const Dict d = with(standing(from, p), {{"Annots", annots.empty() ? Object() : arrayOf(std::move(annots))}, {"B", {}}, {"StructParents", {}}});
        to.put(made[k], importer.copy(Object::ofDict(d)));
    }
    numbers.insert(numbers.begin() + place, made.begin(), made.end());

    // Their fields.
    const Object form = formOf(from);
    if (form.isDict()) {
        std::unordered_set<std::string> names;
        Object ours = formOf(to);
        std::vector<Object> fields = to.at(ours, "Fields").items();
        for (const Object& f : fields) names.insert(read::textString(to.at(to.resolve(f), "T").text()));
        const size_t before = fields.size();
        const Object given = from.at(form, "Fields");
        for (const Object& raw : given.items()) {
            const auto it = importer.numbers().find(raw.ref().num);
            if (!raw.isRef() || it == importer.numbers().end()) continue;
            Object field = to.load({it->second, 0});
            const std::string name = read::textString(to.at(field, "T").text());
            std::string other = name;
            for (int n = 2; !names.insert(other).second; ++n) other = name + "_" + std::to_string(n);
            if (other != name) field = withKeys(field, {{"T", textOf(other)}});
            for (const char* key : {"DA", "Q"}) if (!field.dict().has(key)) field = withKeys(field, {{key, from.at(form, key)}});
            to.put(it->second, field);
            fields.push_back(refOf(it->second));
        }
        if (fields.size() > before) {
            const Object own = to.at(ours, "DR"), other = from.at(form, "DR"), ourFonts = to.at(own, "Font"), theirFonts = from.at(other, "Font");
            Dict fonts = ourFonts.dict();
            for (const auto& [key, font] : theirFonts.dict().entries()) if (!ourFonts.dict().has(key)) fonts.add(key, importer.copy(font));
            fonts.settle();
            ours = withKeys(ours, {{"Fields", arrayOf(std::move(fields))}, {"DR", withKeys(own, {{"Font", Object::ofDict(std::move(fonts))}})}});
            if (!ours.dict().has("DA")) ours = withKeys(ours, {{"DA", from.at(form, "DA")}});
            setForm(to, ours);
            std::vector<int> elsewhere;   // widgets that came along with a field, of pages that did not
            for (size_t i = 0; i < source.size(); ++i) {
                if (taken.count(static_cast<int>(i))) continue;
                for (const int w : widgetsOf(from, source[i])) if (const auto it = importer.numbers().find(w); it != importer.numbers().end()) elsewhere.push_back(it->second);
            }
            dropWidgets(to, elsewhere);
        }
    }

    // Their bookmarks behind ours.
    std::unordered_set<int> seen, seenTheirs;
    std::vector<Bookmark> marks = bookmarks(to, firstBookmark(to), [](const Object& o) { return o; }, true, seen);
    std::vector<Bookmark> more = bookmarks(from, firstBookmark(from), [&](const Object& o) {
        return importer.pages.count(o.items()[0].ref().num) ? importer.copy(o) : Object();
    }, false, seenTheirs);
    writeTree(to, numbers);
    if (!more.empty()) {
        marks.insert(marks.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
        writeBookmarks(to, marks);
    }
    if (labelled) {
        std::vector<std::string> inserted;
        for (const int i : pages) inserted.push_back(theirs[static_cast<size_t>(i)]);
        labels.insert(labels.begin() + place, inserted.begin(), inserted.end());
        writeLabels(to, labels);
    }
}

std::unique_ptr<Document> blank() {
    write::Doc doc;
    const int catalog = doc.reserve(), info = doc.reserve();
    doc.set(catalog, "<< /Type /Catalog /Pages " + write::Doc::ref(doc.add("<< /Type /Pages /Kids [] /Count 0 >>")) + " >>");
    doc.set(info, "<< >>");
    const std::string bytes = doc.finish(catalog, info);
    std::string why;
    bool locked = false;
    return Document::open(std::make_shared<const read::Bytes>(bytes.begin(), bytes.end()), "", why, locked);
}

void insertBlank(Document& doc, int at, double width, double height) {
    std::vector<int> all(doc.pages().size());
    for (size_t i = 0; i < all.size(); ++i) all[i] = static_cast<int>(i);
    const bool labelled = doc.catalog().dict().has("PageLabels");
    std::vector<std::string> labels = labelsOf(doc);
    arrange(doc, all);
    std::vector<int> numbers;
    for (const Page& p : doc.pages()) numbers.push_back(p.ref.num);
    const std::ptrdiff_t place = std::clamp<std::ptrdiff_t>(at, 0, static_cast<std::ptrdiff_t>(numbers.size()));
    numbers.insert(numbers.begin() + place, doc.add(dictOf({{"Type", nameOf("Page")}, {"MediaBox", numbersOf({0, 0, width, height})}, {"Resources", dictOf({})}})));
    writeTree(doc, numbers);
    if (labelled) {
        labels.insert(labels.begin() + place, std::string());
        writeLabels(doc, labels);
    }
}

void rotate(Document& doc, int page, int degrees) {
    const Page p = doc.pages()[static_cast<size_t>(page)];
    setPage(doc, p, {{"Rotate", intOf(((p.rotate + degrees) % 360 + 360) % 360)}});
}

void crop(Document& doc, int page, const std::optional<gfx::Rect>& box) {
    const Page p = doc.pages()[static_cast<size_t>(page)];
    if (!box) {
        const Object paper = inherited(doc, p.dict, "MediaBox");
        setPage(doc, p, {{"CropBox", paper.isNull() ? numbersOf({0, 0, 612, 792}) : paper}});
        return;
    }
    const gfx::Rect r = p.toTopLeft().inverse().map(*box).sorted().intersect(p.box);
    if (r.width() < 1 || r.height() < 1) throw Refused{"the box has nothing of the page in it"};
    setPage(doc, p, {{"CropBox", numbersOf({r.left, r.top, r.right, r.bottom})}});
}

void setInformation(Document& doc, const std::vector<std::pair<std::string, std::string>>& entries) {
    int num = doc.trailer()["Info"].ref().num;
    Dict info = doc.at(doc.trailer(), "Info").dict();
    for (const auto& [key, value] : entries) info.add(key, value.empty() ? Object() : textOf(value));
    info.settle();
    info = with(std::move(info), {{"ModDate", now()}});
    if (!num) {
        num = doc.fresh();
        doc.putTrailer("Info", refOf(num));
    }
    doc.put(num, Object::ofDict(std::move(info)));
    if (doc.catalog().dict().has("Metadata")) setCatalog(doc, {{"Metadata", {}}});   // it says the same, as it was
}

} // namespace bro::pdf::edit
