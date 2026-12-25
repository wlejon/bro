// The structure tree: what its elements are, what they are within, and the text
// that stands for what cannot be read.

#include "pdf/check/checker.h"

#include <algorithm>
#include <initializer_list>

namespace bro::pdf::check {

namespace {

constexpr size_t kMostElements = 1'000'000;

const std::set<std::string, std::less<>>& standardTypes() {
    static const std::set<std::string, std::less<>> all = {
        "Document", "Part", "Art", "Sect", "Div", "BlockQuote", "Caption", "TOC", "TOCI", "Index", "NonStruct", "Private",
        "P", "H", "H1", "H2", "H3", "H4", "H5", "H6", "L", "LI", "Lbl", "LBody", "Table", "TR", "TH", "TD", "THead", "TBody", "TFoot",
        "Span", "Quote", "Note", "Reference", "BibEntry", "Code", "Link", "Annot", "Ruby", "Warichu", "RB", "RT", "RP", "WT", "WP",
        "Figure", "Formula", "Form"};
    return all;
}

bool oneOf(const std::string& s, std::initializer_list<std::string_view> all) {
    return std::find(all.begin(), all.end(), std::string_view(s)) != all.end();
}

int headingLevel(const std::string& type) { return type.size() == 2 && type[0] == 'H' && type[1] >= '1' && type[1] <= '6' ? type[1] - '0' : 0; }

// "en", "de-CH", "x-klingon"; empty says that it is not known.
bool isLanguage(const std::string& s) {
    size_t part = 0, at = 0;
    for (const char c : s) {
        if (c == '-') {
            if (at == 0) return false;
            ++part;
            at = 0;
            continue;
        }
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'), digit = c >= '0' && c <= '9';
        if (!(letter || (digit && part > 0)) || ++at > 8) return false;
    }
    return s.empty() || at > 0;
}

} // namespace

void Checker::structure() {
    if (!(report_.asked & (kLevelA | kUa1))) return;
    const Object tree = at(doc_.catalog(), "StructTreeRoot");
    if (!tree.isDict()) {
        fail(R::StructureTree);
        return;
    }
    const Object roles = at(tree, "RoleMap");
    for (const auto& [type, to] : roles.dict().entries())
        if (standardTypes().count(type)) fail(R::StandardTypes, type + " is mapped to " + doc_.resolve(to).text());
    const Object& kids = tree.dict()["K"];
    if (const Object all = doc_.resolve(kids); all.isArray()) {
        for (const Object& k : all.items()) element(k, -1, 0);
    } else {
        element(kids, -1, 0);
    }
    if (elements_.empty()) fail(R::StructureTree, "it is empty");
    nesting();
    headings();
    alternatives();
    language();
}

std::string Checker::standardType(const std::string& type, int num) {
    const Object roles = at(at(doc_.catalog(), "StructTreeRoot"), "RoleMap");
    std::string t = type;
    for (int i = 0; i < 32; ++i) {
        if (standardTypes().count(t)) return t;
        const Object to = at(roles, t);
        if (!to.isName()) {
            fail(R::StructureType, type.empty() ? std::string("an element has none") : type, num);
            return t;
        }
        t = to.text();
    }
    fail(R::StructureType, type + " is mapped in a circle", num);
    return {};
}

void Checker::element(const Object& raw, int parent, int depth) {
    const Object o = doc_.resolve(raw);
    if (!o.isDict() || depth > 200 || elements_.size() >= kMostElements || doc_.budget.spent()) return;
    if (raw.isRef() && !elementsSeen_.insert(raw.ref().num).second) return;
    const int self = static_cast<int>(elements_.size());
    elements_.emplace_back();
    {
        Element e;
        e.dict = o;
        e.num = raw.ref().num;
        e.parent = parent;
        e.type = standardType(at(o, "S").text(), e.num);
        elements_.back() = std::move(e);
    }
    if (parent >= 0) elements_[static_cast<size_t>(parent)].kids.push_back(self);

    const int page = o.dict()["Pg"].ref().num;
    const auto kid = [&](const Object& k) {
        const Object v = doc_.resolve(k);
        if (v.isInt()) {
            marks_.insert({page, v.integer()});
            elements_[static_cast<size_t>(self)].content = true;
        } else if (at(v, "Type").isName("MCR")) {
            const Dict& d = v.dict();
            marks_.insert({d.has("Stm") ? d["Stm"].ref().num : d.has("Pg") ? d["Pg"].ref().num : page, at(v, "MCID").integer()});
            elements_[static_cast<size_t>(self)].content = true;
        } else if (at(v, "Type").isName("OBJR")) {
            objectsIn_[v.dict()["Obj"].ref().num] = self;
            elements_[static_cast<size_t>(self)].content = true;
        } else if (v.isDict()) {
            element(k, self, depth + 1);
        }
    };
    const Object& kids = o.dict()["K"];
    if (const Object all = doc_.resolve(kids); all.isArray()) {
        for (const Object& k : all.items()) kid(k);
    } else if (!kids.isNull()) {
        kid(kids);
    }
}

bool Checker::isIn(int element, std::string_view type) const {
    for (; element >= 0; element = elements_[static_cast<size_t>(element)].parent)
        if (elements_[static_cast<size_t>(element)].type == type) return true;
    return false;
}

Object Checker::attribute(const Element& e, std::string_view key) {
    const auto in = [&](const Object& given) -> Object {
        if (given.isDict() || given.isStream()) return at(given, key);
        for (const Object& a : doc_.list(given))
            if (const Object v = at(a, key); !v.isNull()) return v;
        return {};
    };
    if (const Object own = in(at(e.dict, "A")); !own.isNull()) return own;
    const Object classes = at(at(doc_.catalog(), "StructTreeRoot"), "ClassMap");
    const Object named = at(e.dict, "C");
    if (named.isName()) return in(at(classes, named.text()));
    for (const Object& name : doc_.list(named))
        if (name.isName())
            if (const Object v = in(at(classes, name.text())); !v.isNull()) return v;
    return {};
}

void Checker::nesting() {
    // What each may have in it, and be in.
    struct Law {
        std::string_view type;
        R rule;
        std::vector<std::string_view> kids, parents;
    };
    const auto among = [](const std::string& type, const std::vector<std::string_view>& all) {
        return std::find(all.begin(), all.end(), std::string_view(type)) != all.end();
    };
    static const Law laws[] = {
        {"Table", R::TableParts, {"TR", "THead", "TBody", "TFoot", "Caption"}, {}},
        {"THead", R::TableParts, {"TR"}, {"Table"}},
        {"TBody", R::TableParts, {"TR"}, {"Table"}},
        {"TFoot", R::TableParts, {"TR"}, {"Table"}},
        {"TR", R::TableParts, {"TH", "TD"}, {"Table", "THead", "TBody", "TFoot"}},
        {"TH", R::TableParts, {}, {"TR"}},
        {"TD", R::TableParts, {}, {"TR"}},
        {"L", R::ListParts, {"L", "LI", "Caption"}, {}},
        {"LI", R::ListParts, {"Lbl", "LBody"}, {"L"}},
        {"LBody", R::ListParts, {}, {"LI"}},
    };
    for (const Element& e : elements_) {
        for (const Law& law : laws) {
            if (law.type != e.type) continue;
            const std::string above = e.parent < 0 ? std::string("nothing") : elements_[static_cast<size_t>(e.parent)].type;
            if (!law.parents.empty() && !among(above, law.parents)) fail(law.rule, e.type + " in " + above, e.num);
            if (law.kids.empty()) continue;
            if (e.content) fail(law.rule, "content in " + e.type + " itself", e.num);
            for (const int k : e.kids)
                if (const Element& kid = elements_[static_cast<size_t>(k)]; !among(kid.type, law.kids)) fail(law.rule, kid.type + " in " + e.type, kid.num);
        }
        if (e.type != "TH") continue;
        const Object scope = attribute(e, "Scope");
        if (!oneOf(scope.text(), {"Row", "Column", "Both"}) && at(e.dict, "ID").text().empty()) fail(R::HeaderCells, {}, e.num);
    }
}

void Checker::headings() {
    int last = 0;
    bool numbered = false, plain = false;
    for (const Element& e : elements_) {   // in the order of the tree
        plain = plain || e.type == "H";
        const int level = headingLevel(e.type);
        if (!level) continue;
        numbered = true;
        if (level > last + 1) fail(R::HeadingOrder, e.type + (last ? " after H" + std::to_string(last) : std::string(" is the first")), e.num);
        last = level;
    }
    if (plain && numbered) fail(R::HeadingKinds);
}

void Checker::alternatives() {
    std::set<std::string> ids;
    for (const Element& e : elements_) {
        const bool said = !at(e.dict, "Alt").text().empty() || !at(e.dict, "ActualText").text().empty();
        if (e.type == "Figure" && !said) fail(R::FigureText, {}, e.num);
        if (e.type == "Formula" && !said) fail(R::FormulaText, {}, e.num);
        if (e.type != "Note") continue;
        const std::string id = at(e.dict, "ID").text();
        if (id.empty()) fail(R::NoteId, "one has none", e.num);
        else if (!ids.insert(id).second) fail(R::NoteId, "two have the same", e.num);
    }
}

void Checker::language() {
    const Object all = at(doc_.catalog(), "Lang");
    if (all.isString() && !isLanguage(all.text())) fail(R::LanguageCode, read::textString(all.text()));
    const bool known = all.isString() && !all.text().empty();
    for (const Element& e : elements_) {
        if (const Object own = at(e.dict, "Lang"); own.isString() && !isLanguage(read::textString(own.text())))
            fail(R::LanguageCode, read::textString(own.text()), e.num);
        if (known || !e.content) continue;
        const Element* in = &e;
        while (in && at(in->dict, "Lang").text().empty()) in = in->parent < 0 ? nullptr : &elements_[static_cast<size_t>(in->parent)];
        if (!in) fail(R::Language, {}, e.num);
    }
}

} // namespace bro::pdf::check
