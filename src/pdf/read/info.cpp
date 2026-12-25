#include "pdf/read/info.h"

#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace bro::pdf::read {

std::string isoDate(const std::string& s) {
    size_t i = s.compare(0, 2, "D:") == 0 ? 2 : 0;
    const auto digits = [&](size_t n, const char* other) {
        std::string d;
        while (d.size() < n && i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) d.push_back(s[i++]);
        return d.size() == n ? d : std::string(other);
    };
    std::string out = digits(4, "");
    if (out.empty()) return s;
    for (int k = 0; k < 2; ++k) (out += '-') += digits(2, "01");
    if (i >= s.size()) return out;
    for (const char c : {'T', ':', ':'}) (out += c) += digits(2, "00");
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
        out.push_back(s[i++]);
        out += digits(2, "00");
        if (i < s.size() && s[i] == '\'') ++i;
        out += ':';
        out += digits(2, "00");
    } else if (i < s.size() && s[i] == 'Z') {
        out.push_back('Z');
    }
    return out;
}

namespace {

constexpr size_t kMost = 50'000;

/// The value under a key in a name tree.
Object inNameTree(Document& doc, const Object& root, const std::string& key) {
    std::vector<Object> open{root};
    for (size_t steps = 0; !open.empty() && steps < 10'000 && !doc.budget.spent(); ++steps) {
        const Object node = doc.resolve(open.back());
        open.pop_back();
        const std::vector<Object> limits = doc.list(node.dict()["Limits"]);
        if (limits.size() >= 2 && (key < limits[0].text() || key > limits[1].text())) continue;
        const Object names = doc.at(node, "Names");
        for (size_t i = 0; i + 1 < names.items().size(); i += 2)
            if (doc.resolve(names.items()[i]).text() == key) return doc.resolve(names.items()[i + 1]);
        const Object kids = doc.at(node, "Kids");
        for (const Object& k : kids.items()) if (open.size() < kMost) open.push_back(k);
    }
    return {};
}

Destination destination(Document& doc, const Object& object, int depth = 0) {
    Destination out;
    const Object d = doc.resolve(object);
    if (depth > 4) return out;
    if (d.isName() || d.isString()) {
        const Object old = doc.at(doc.at(doc.catalog(), "Dests"), d.text());
        return destination(doc, old.isNull() ? inNameTree(doc, doc.at(doc.at(doc.catalog(), "Names"), "Dests"), d.text()) : old, depth + 1);
    }
    if (d.isDict()) return destination(doc, d.dict()["D"], depth + 1);
    const std::vector<Object>& a = d.items();
    if (a.empty()) return out;
    out.page = a[0].isRef() ? doc.pageOf(a[0].ref()) : a[0].isInt() ? a[0].integer() : -1;
    const std::vector<Page>& pages = doc.pages();
    if (out.page < 0 || out.page >= static_cast<int>(pages.size())) {
        out.page = -1;
        return out;
    }
    const std::string kind = a.size() > 1 ? doc.resolve(a[1]).text() : "";
    const auto number = [&](size_t i) -> std::optional<float> {
        const Object v = i < a.size() ? doc.resolve(a[i]) : Object();
        return v.isNumber() ? std::optional<float>(static_cast<float>(v.number())) : std::nullopt;
    };
    std::optional<float> x, y;
    if (kind == "XYZ") x = number(2), y = number(3);
    else if (kind == "FitH" || kind == "FitBH") y = number(2);
    else if (kind == "FitV" || kind == "FitBV") x = number(2);
    else if (kind == "FitR") x = number(2), y = number(5);
    const Page& page = pages[static_cast<size_t>(out.page)];
    const gfx::Point p = page.toTopLeft().map(gfx::Point{x.value_or(page.box.left), y.value_or(page.box.bottom)});
    const bool turned = page.rotate % 180 != 0;
    if (turned ? y.has_value() : x.has_value()) out.x = p.x;
    if (turned ? x.has_value() : y.has_value()) out.y = p.y;
    return out;
}

/// Where a link or an outline's item leads, by its action or its destination.
void lead(Document& doc, const Object& from, Destination& to, std::string& url) {
    const Object action = doc.at(from, "A");
    if (action.isDict()) {
        const Object kind = doc.at(action, "S");
        if (kind.isName("URI")) url = textString(doc.at(action, "URI").text());
        else if (kind.isName("GoTo")) to = destination(doc, action.dict()["D"]);
        else if (kind.isName("GoToR") || kind.isName("Launch")) {
            const Object file = doc.at(action, "F");
            url = textString(file.isString() ? file.text() : doc.at(file, file.dict().has("UF") ? "UF" : "F").text());
        }
    } else if (from.dict().has("Dest")) {
        to = destination(doc, from.dict()["Dest"]);
    }
}

gfx::Rect boxOn(Document& doc, int page, const Object& annotation) {
    const std::vector<double> r = doc.numbers(annotation.dict()["Rect"]);
    if (r.size() < 4 || page < 0) return {};
    return doc.pages()[static_cast<size_t>(page)].toTopLeft().map(
        gfx::Rect{static_cast<float>(r[0]), static_cast<float>(r[1]), static_cast<float>(r[2]), static_cast<float>(r[3])}.sorted());
}

std::string roman(int n) {
    static constexpr std::pair<int, const char*> kParts[] = {{1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"}, {50, "l"},
                                                             {40, "xl"},  {10, "x"},   {9, "ix"},  {5, "v"},    {4, "iv"},  {1, "i"}};
    std::string out;
    if (n > 5000) return std::to_string(n);
    for (const auto& [value, s] : kParts) for (; n >= value; n -= value) out += s;
    return out;
}

class Form {
public:
    Form(Document& doc, std::vector<Field>& out) : doc_(doc), out_(out) {
        const std::vector<Page>& pages = doc.pages();
        for (size_t i = 0; i < pages.size() && !doc.budget.spent(); ++i) {
            const Object annots = doc.at(pages[i].dict, "Annots");
            for (const Object& a : annots.items()) if (a.isRef()) pageOf_.emplace(a.ref().num, static_cast<int>(i));
        }
    }

    void walk(const Object& raw, const std::string& prefix, Dict inherited, int depth) {
        if (depth > 32 || out_.size() >= kMost || doc_.budget.spent()) return;
        const int num = raw.ref().num;
        if (num && !seen_.insert(num).second) return;
        const Object node = doc_.resolve(raw);
        if (!node.isDict()) return;
        const Dict& d = node.dict();
        for (const char* key : {"FT", "Ff", "V", "Opt", "MaxLen", "TU"}) if (d.has(key)) inherited.add(key, doc_.at(d, key));
        inherited.settle();
        std::string name = prefix;
        if (d.has("T")) name += (prefix.empty() ? "" : ".") + textString(doc_.at(d, "T").text());
        const Object kids = doc_.at(d, "Kids");
        bool parts = false;
        for (const Object& k : kids.items()) parts = parts || doc_.resolve(k).dict().has("T") || doc_.resolve(k).dict().has("Kids");
        if (parts || (!kids.items().empty() && inherited["FT"].isName("Btn"))) {
            for (const Object& k : kids.items()) walk(k, name, inherited, depth + 1);
            return;
        }
        // A field shown in several places is told of once, where it is first.
        const Object first = kids.items().empty() ? raw : kids.items()[0];
        add(inherited, name, doc_.resolve(first), first.ref().num);
    }

private:
    void add(const Dict& d, const std::string& name, const Object& widget, int num) {
        Field f;
        f.name = name;
        f.label = textString(d["TU"].text());
        const int flags = d["Ff"].integer();
        f.readOnly = flags & 1;
        f.required = flags & 2;
        const Object &kind = d["FT"], &value = d["V"];
        const auto text = [&](const Object& v) { return v.isStream() ? textString(asText(doc_.bytes(v))) : textString(v.text()); };
        if (kind.isName("Tx")) {
            f.type = "text";
            f.multiline = flags & 4096;
            f.maxLength = std::max(0, d["MaxLen"].integer());
            if (!value.isNull()) f.value = {text(value)};
        } else if (kind.isName("Btn")) {
            f.type = flags & 65536 ? "button" : flags & 32768 ? "radio" : "checkbox";
            std::string on;
            const Object looks = doc_.at(doc_.at(widget, "AP"), "N");
            if (looks.isDict()) for (const auto& [k, v] : looks.dict().entries()) if (k != "Off") on = k;
            const std::string state = doc_.at(widget, "AS").text();
            f.checked = !state.empty() ? state != "Off" : !on.empty() && value.text() == on;
            if (!on.empty()) f.value = {textString(on)};
        } else if (kind.isName("Ch")) {
            f.type = "choice";
            for (const Object& o : doc_.list(d["Opt"])) {
                if (f.options.size() >= kMost) break;
                if (o.items().size() >= 2) f.options.emplace_back(text(doc_.resolve(o.items()[0])), text(doc_.resolve(o.items()[1])));
                else f.options.emplace_back(text(o), text(o));
            }
            if (value.isArray()) for (const Object& v : doc_.list(value)) f.value.push_back(text(v));
            else if (!value.isNull()) f.value = {text(value)};
        } else if (kind.isName("Sig")) {
            f.type = "signature";
            f.signedAlready = value.isDict();
        } else {
            return;
        }
        if (const auto it = pageOf_.find(num); it != pageOf_.end()) f.page = it->second;
        else if (widget.dict()["P"].isRef()) f.page = doc_.pageOf(widget.dict()["P"].ref());
        f.box = boxOn(doc_, f.page, widget);
        out_.push_back(std::move(f));
    }
    static std::string asText(const Bytes& b) { return std::string(b.begin(), b.end()); }

    Document& doc_;
    std::vector<Field>& out_;
    std::unordered_set<int> seen_;
    std::unordered_map<int, int> pageOf_;
};

} // namespace

Object explicitDestination(Document& doc, const Object& from) {
    Object d = doc.resolve(from);
    for (int i = 0; i < 4 && !d.isArray(); ++i) {
        if (d.isDict()) d = doc.at(d, "D");
        else if (d.isName() || d.isString()) {
            const Object old = doc.at(doc.at(doc.catalog(), "Dests"), d.text());
            d = old.isNull() ? inNameTree(doc, doc.at(doc.at(doc.catalog(), "Names"), "Dests"), d.text()) : old;
        } else break;
    }
    return d.isArray() && !d.items().empty() ? d : Object();
}

std::vector<std::pair<std::string, std::string>> information(Document& doc) {
    std::vector<std::pair<std::string, std::string>> out;
    const Object info = doc.at(doc.trailer(), "Info");
    for (const auto& [key, raw] : info.dict().entries()) {
        const Object v = doc.resolve(raw);
        if (out.size() >= 1000 || !(v.isString() || v.isName())) continue;
        const std::string text = textString(v.text());
        out.emplace_back(textString(key), key == "CreationDate" || key == "ModDate" ? isoDate(text) : text);
    }
    return out;
}

std::vector<OutlineItem> outline(Document& doc) {
    std::vector<OutlineItem> out;
    std::unordered_set<int> seen;
    // What is next at each depth.
    std::vector<Object> open{doc.at(doc.catalog(), "Outlines").dict()["First"]};
    while (!open.empty() && out.size() < kMost && !doc.budget.spent()) {
        const Object raw = open.back();
        const Object o = doc.resolve(raw);
        if (!o.isDict() || (raw.isRef() && !seen.insert(raw.ref().num).second)) {
            open.pop_back();
            continue;
        }
        OutlineItem item;
        item.title = textString(doc.at(o, "Title").text());
        item.depth = static_cast<int>(open.size()) - 1;
        item.open = doc.at(o, "Count").integer() > 0;
        const int style = doc.at(o, "F").integer();
        item.italic = style & 1;
        item.bold = style & 2;
        lead(doc, o, item.to, item.url);
        out.push_back(std::move(item));
        open.back() = o.dict()["Next"];
        if (o.dict().has("First") && open.size() < 64) open.push_back(o.dict()["First"]);
    }
    return out;
}

std::vector<Link> links(Document& doc, int page) {
    std::vector<Link> out;
    const std::vector<Page>& pages = doc.pages();
    if (page < 0 || page >= static_cast<int>(pages.size())) return out;
    const Object annots = doc.at(pages[static_cast<size_t>(page)].dict, "Annots");
    for (const Object& raw : annots.items()) {
        if (out.size() >= kMost || doc.budget.spent()) break;
        const Object a = doc.resolve(raw);
        if (!doc.at(a, "Subtype").isName("Link")) continue;
        Link l;
        lead(doc, a, l.to, l.url);
        if (l.url.empty() && l.to.page < 0) continue;
        l.box = boxOn(doc, page, a);
        out.push_back(std::move(l));
    }
    return out;
}

std::vector<Field> fields(Document& doc) {
    std::vector<Field> out;
    const Object form = doc.at(doc.catalog(), "AcroForm");
    if (!form.isDict()) return out;
    Form walker(doc, out);
    const Object all = doc.at(form, "Fields");
    for (const Object& f : all.items()) walker.walk(f, "", Dict(), 0);
    return out;
}

std::string pageLabel(Document& doc, int page) {
    // A number tree: the entry with the greatest index not beyond the page.
    std::vector<Object> open{doc.at(doc.catalog(), "PageLabels")};
    int best = -1;
    Object label;
    for (size_t steps = 0; !open.empty() && steps < 10'000; ++steps) {
        const Object node = doc.resolve(open.back());
        open.pop_back();
        const Object nums = doc.at(node, "Nums");
        for (size_t i = 0; i + 1 < nums.items().size(); i += 2) {
            const int at = doc.resolve(nums.items()[i]).integer(-1);
            if (at > page || at <= best) continue;
            best = at;
            label = doc.resolve(nums.items()[i + 1]);
        }
        const Object kids = doc.at(node, "Kids");
        for (const Object& k : kids.items()) if (open.size() < kMost) open.push_back(k);
    }
    if (best < 0) return "";
    std::string out = textString(doc.at(label, "P").text());
    const int n = static_cast<int>(std::clamp<int64_t>(int64_t{doc.at(label, "St").integer(1)} + page - best, 1, 1'000'000'000));
    const std::string style = doc.at(label, "S").text();
    if (style == "D") out += std::to_string(n);
    else if (style == "r" || style == "R") {
        std::string r = roman(n);
        if (style == "R") for (char& c : r) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        out += r;
    } else if (style == "a" || style == "A") {
        out += std::string(static_cast<size_t>(std::min((n - 1) / 26 + 1, 100)), static_cast<char>((style == "a" ? 'a' : 'A') + (n - 1) % 26));
    }
    return out;
}

} // namespace bro::pdf::read
