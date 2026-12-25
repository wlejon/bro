#include "pdf/edit/objects.h"

#include "pdf/write/doc.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>

namespace bro::pdf::edit {

Object nameOf(std::string s) { return Object::ofText(Object::Kind::Name, std::move(s)); }
Object bytesOf(std::string s) { return Object::ofText(Object::Kind::String, std::move(s)); }

Object textOf(std::string_view utf8) {
    for (const char c : utf8)
        if (static_cast<unsigned char>(c) >= 0x7F || (static_cast<unsigned char>(c) < 0x20 && c != '\n' && c != '\r' && c != '\t'))
            return bytesOf("\xFE\xFF" + write::utf16be(utf8));
    return bytesOf(std::string(utf8));
}

Object arrayOf(std::vector<Object> items) { return Object::ofArray(std::move(items)); }

Object numbersOf(std::initializer_list<double> v) {
    std::vector<Object> items;
    for (const double d : v) items.push_back(realOf(d));
    return arrayOf(std::move(items));
}

Dict with(Dict d, std::initializer_list<std::pair<const char*, Object>> entries) {
    for (const auto& [key, value] : entries) d.add(key, value);
    d.settle();
    return d;
}

Object dictOf(std::initializer_list<std::pair<const char*, Object>> entries) { return Object::ofDict(with(Dict(), entries)); }
Object withKeys(const Object& dict, std::initializer_list<std::pair<const char*, Object>> entries) { return Object::ofDict(with(dict.dict(), entries)); }

Object streamOf(Dict d, std::string_view data) {
    std::string packed = data.size() > 64 ? write::deflate(data) : std::string();
    const bool use = !packed.empty() && packed.size() < data.size();
    const std::string_view bytes = use ? std::string_view(packed) : data;
    read::StreamBody b;
    b.own = std::make_shared<const read::Bytes>(bytes.begin(), bytes.end());
    b.data = b.own->data();
    b.size = b.own->size();
    b.dict = with(std::move(d), {{"Filter", use ? nameOf("FlateDecode") : Object()}, {"DecodeParms", {}}, {"F", {}}, {"FFilter", {}}, {"FDecodeParms", {}}, {"DL", {}},
                                 {"Length", intOf(static_cast<int64_t>(b.size))}});
    return Object::ofStream(std::move(b));
}

Object now() {
    using namespace std::chrono;
    const sys_seconds at = floor<seconds>(system_clock::now());
    const sys_days day = floor<days>(at);
    const year_month_day date{day};
    const hh_mm_ss<seconds> time{at - day};
    char text[40];
    std::snprintf(text, sizeof text, "D:%04d%02u%02u%02d%02d%02dZ", static_cast<int>(date.year()), static_cast<unsigned>(date.month()),
                  static_cast<unsigned>(date.day()), static_cast<int>(time.hours().count()), static_cast<int>(time.minutes().count()),
                  static_cast<int>(time.seconds().count()));
    return bytesOf(text);
}

Object inherited(Document& doc, const Object& node, std::string_view key) {
    Object o = node;
    for (int i = 0; i < 64 && o.isDict(); ++i) {
        if (o.dict().has(key)) return o.dict()[key];
        o = doc.at(o, "Parent");
    }
    return {};
}

void setCatalog(Document& doc, std::initializer_list<std::pair<const char*, Object>> entries) {
    const Object changed = Object::ofDict(with(with(doc.catalog().dict(), {{"Type", nameOf("Catalog")}}), entries));
    if (const int num = doc.trailer()["Root"].ref().num) {
        doc.put(num, changed);
        return;
    }
    const int num = doc.fresh();
    doc.putTrailer("Root", refOf(num));
    doc.put(num, changed);
}

Object formOf(Document& doc) { return doc.at(doc.catalog(), "AcroForm"); }

void setForm(Document& doc, Object form) {
    if (const int num = doc.catalog().dict()["AcroForm"].ref().num) doc.put(num, std::move(form));
    else setCatalog(doc, {{"AcroForm", refOf(doc.add(std::move(form)))}});
}

void setPage(Document& doc, const Page& page, std::initializer_list<std::pair<const char*, Object>> entries) {
    if (!page.ref.num) throw Refused{"the page is not an object of the file"};
    const int num = page.ref.num;
    doc.put(num, withKeys(doc.load(page.ref), entries));   // `page` may be gone after this
}

gfx::Color colourOf(Document& doc, const Object& array, bool& given) {
    const std::vector<double> c = doc.numbers(array);
    const auto f = [&](size_t i) { return static_cast<float>(std::clamp(c[i], 0.0, 1.0)); };
    given = c.size() == 1 || c.size() == 3 || c.size() == 4;
    if (c.size() == 1) return {f(0), f(0), f(0), 1};
    if (c.size() == 3) return {f(0), f(1), f(2), 1};
    if (c.size() == 4) return {(1 - f(0)) * (1 - f(3)), (1 - f(1)) * (1 - f(3)), (1 - f(2)) * (1 - f(3)), 1};
    return {0, 0, 0, 1};
}

TextLook textLook(Document& doc, const std::string& code) {
    TextLook look;
    read::Parser in(reinterpret_cast<const uint8_t*>(code.data()), code.size(), 0, false);
    std::vector<Object> args;
    for (int i = 0; i < 200; ++i) {
        const Object o = in.next();
        if (o.kind() == Object::Kind::End) break;
        if (o.kind() != Object::Kind::Keyword) {
            args.push_back(o);
            continue;
        }
        const size_t count = o.isKeyword("g") ? 1 : o.isKeyword("rg") ? 3 : o.isKeyword("k") ? 4 : 0;
        if (o.isKeyword("Tf") && args.size() >= 2) {
            look.font = args[0].text();
            look.size = static_cast<float>(std::clamp(args[1].number(), 0.0, 1000.0));
        } else if (count && args.size() == count) {
            bool given = false;
            look.color = colourOf(doc, arrayOf(args), given);
        }
        args.clear();
    }
    return look;
}

int numbered(Document& doc, const Object& o) { return o.isRef() ? o.ref().num : doc.add(o); }

// ---- From one document to another ------------------------------------------

Object Importer::mapped(const Object& o, int depth) {
    if (depth > 80) return {};
    if (o.isRef()) {
        Object target = o;
        for (int i = 0; i < 32 && from_.load(target.ref()).isRef(); ++i) target = from_.load(target.ref());
        const int num = target.ref().num;
        if (const auto page = pages.find(num); page != pages.end()) return refOf(page->second);
        if (const auto known = numbers_.find(num); known != numbers_.end()) return refOf(known->second);
        const Object there = from_.load(target.ref());
        const Object& kind = there.dict()["Type"];
        if (there.isNull() || kind.isName("Page") || kind.isName("Pages") || kind.isName("Catalog") || from_.pageOf(target.ref()) >= 0) return {};
        const int made = to_.fresh();
        numbers_[num] = made;
        open_.emplace_back(target.ref(), made);
        return refOf(made);
    }
    if (o.isArray()) {
        std::vector<Object> items;
        items.reserve(o.items().size());
        for (const Object& i : o.items()) items.push_back(mapped(i, depth + 1));
        return arrayOf(std::move(items));
    }
    if (o.isDict() || o.isStream()) {
        Dict d;
        for (const auto& [key, value] : o.dict().entries())
            if (key != "StructParent" && key != "StructParents") d.add(key, mapped(value, depth + 1));   // the structure they lead to stays behind
        if (o.isDict()) return Object::ofDict(std::move(d));
        // The bytes as they are, but no longer encrypted, nor of the other file.
        const std::vector<Object> filters = o.dict()["Filter"].isName() ? std::vector<Object>{o.dict()["Filter"]} : from_.list(o.dict()["Filter"]);
        if (!filters.empty() && filters[0].isName("Crypt")) {
            const std::vector<Object> parms = from_.list(o.dict()["DecodeParms"]);
            d = with(std::move(d), {{"Filter", arrayOf({filters.begin() + 1, filters.end()})},
                                    {"DecodeParms", parms.empty() ? Object() : from_.whole(arrayOf({parms.begin() + 1, parms.end()}))}});
        }
        read::StreamBody b;
        b.own = std::make_shared<const read::Bytes>(from_.stored(o));
        b.data = b.own->data();
        b.size = b.own->size();
        b.dict = with(std::move(d), {{"Length", intOf(static_cast<int64_t>(b.size))}});
        return Object::ofStream(std::move(b));
    }
    return o;
}

Object Importer::copy(const Object& o) {
    Object out = mapped(o, 0);
    while (!open_.empty()) {
        const auto [ref, num] = open_.back();
        open_.pop_back();
        if (from_.budget.spent()) throw Refused{"it takes too long, or too much memory"};
        Object made = mapped(from_.load(ref), 0);
        if (const read::StreamBody* b = made.stream()) from_.budget.take(b->size);
        to_.put(num, std::move(made));
    }
    return out;
}

} // namespace bro::pdf::edit
