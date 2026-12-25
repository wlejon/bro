#include "pdf/edit/save.h"

#include "pdf/edit/pages.h"
#include "pdf/write/doc.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>

namespace bro::pdf::edit {

namespace {

using read::Crypt;

constexpr size_t kPack = 200;               // objects to an object stream
constexpr size_t kLargest = size_t{4} << 30;

/// Writes objects, their references renumbered and their strings encrypted.
struct Writer {
    std::string& out;
    std::function<int(Ref)> number;   // 0 for one that is not to be; empty: as they are
    const Crypt* crypt = nullptr;     // for the strings of object `id`
    Ref id;
    bool scrub = false, unsign = false;

    void put(const Object& o, int depth = 0) {
        using Kind = Object::Kind;
        switch (o.kind()) {
        case Kind::Bool: out += o.boolean() ? "true" : "false"; return;
        case Kind::Int: out += std::to_string(static_cast<int64_t>(o.number())); return;
        case Kind::Real: {
            const double v = std::fabs(o.number());
            if (v >= 1e9) out += std::to_string(static_cast<int64_t>(std::clamp(o.number(), -9e15, 9e15)));
            else out += write::num(o.number(), v < 1000 ? 10 : 5);
            return;
        }
        case Kind::String: string(o.text()); return;
        case Kind::Name: out += write::name(o.text()); return;
        case Kind::Keyword: out += o.text(); return;
        case Kind::Ref: {
            const int num = number ? number(o.ref()) : o.ref().num;
            if (num) out += std::to_string(num) + ' ' + std::to_string(number ? 0 : o.ref().gen) + " R";
            else out += "null";
            return;
        }
        case Kind::Array:
            out += '[';
            for (size_t i = 0; i < o.items().size() && depth < 100; ++i) {
                if (i) out += ' ';
                put(o.items()[i], depth + 1);
            }
            out += ']';
            return;
        case Kind::Dict: dict(o.dict(), depth); return;
        default: out += "null"; return;
        }
    }

    void dict(const Dict& d, int depth) {
        // Of the structure tree, what is of a page that was taken out goes too.
        const bool gone = number && d.has("S") && d["Pg"].isRef() && !number(d["Pg"].ref());
        if (depth > 100 || gone || (unsign && isSignature(d))) {
            out += "null";
            return;
        }
        // An element of the structure tree: what it says instead of the page.
        const bool element = scrub && d.has("S") && (d.has("K") || d.has("P"));
        out += "<<";
        for (const auto& [key, value] : d.entries()) {
            if (value.isNull() || (unsign && key == "SigFlags")) continue;
            if (element && (key == "ActualText" || key == "Alt" || key == "E" || key == "T")) continue;
            out += write::name(key) + ' ';
            if (key == "Contents" && isSignature(d)) out += write::hexString(value.text());   // never encrypted
            else put(value, depth + 1);
        }
        out += ">>";
    }

    static bool isSignature(const Dict& d) { return d["ByteRange"].isArray() && d["Contents"].isString(); }

private:
    void string(const std::string& plain) {
        const std::string s = crypt ? crypt->seal(plain, id, Crypt::What::String) : plain;
        size_t odd = 0;
        for (const char c : s) odd += static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) >= 0x7F ? 1 : 0;
        out += odd * 3 > s.size() ? write::hexString(s) : write::literal(s);
    }
};

/// A stream object's body. `stored` are its bytes, not encrypted.
void putStream(Writer& w, Document& doc, const Object& o, const Crypt* crypt) {
    Dict d = o.dict();
    std::string bytes;
    {
        const read::Bytes stored = doc.stored(o);
        bytes.assign(stored.begin(), stored.end());
    }
    doc.budget.take(bytes.size());
    const Object filter = doc.at(d, "Filter");
    const std::vector<Object> filters = filter.isArray() ? doc.list(filter) : std::vector<Object>{filter};
    if (filters.size() && filters[0].isName("Crypt")) {   // it is as the others from here on
        const std::vector<Object> parms = doc.list(d["DecodeParms"]);
        d = with(std::move(d), {{"Filter", arrayOf({filters.begin() + 1, filters.end()})},
                                {"DecodeParms", parms.size() > 1 ? arrayOf({parms.begin() + 1, parms.end()}) : Object()}});
    }
    if (crypt) {
        const Object type = doc.at(d, "Type");
        if (!type.isName("Metadata") || crypt->sealsMetadata()) bytes = crypt->seal(bytes, w.id, type.isName("EmbeddedFile") ? Crypt::What::File : Crypt::What::Stream);
    }
    w.dict(with(std::move(d), {{"Length", intOf(static_cast<int64_t>(bytes.size()))}}), 0);
    w.out += "\nstream\n";
    w.out += bytes;
    w.out += "\nendstream";
}

struct Place {
    int kind = 1;      // 1: at `at`; 2: number `at` within stream `pack`
    uint64_t at = 0;
    int pack = 0;
};

/// The cross-references as a stream, which is the object `num`.
void putXrefStream(std::string& out, int num, std::map<int, Place> places, Dict trailer) {
    const uint64_t at = out.size();
    places[num] = {1, at, 0};
    std::string rows;
    std::vector<Object> index;
    int previous = -2;
    double from = 0, count = 0;
    const auto section = [&] {
        if (!count) return;
        index.push_back(realOf(from));
        index.push_back(realOf(count));
    };
    for (const auto& [n, p] : places) {
        if (n != previous + 1) {
            section();
            from = n;
            count = 0;
        }
        ++count;
        previous = n;
        const uint64_t second = p.kind == 2 ? static_cast<uint64_t>(p.pack) : p.at, third = p.kind == 2 ? p.at : 0;
        rows.push_back(static_cast<char>(p.kind));
        for (int i = 4; i--;) rows.push_back(static_cast<char>(second >> (8 * i)));
        for (int i = 2; i--;) rows.push_back(static_cast<char>(third >> (8 * i)));
    }
    section();
    std::string packed = write::deflate(rows);
    trailer = with(std::move(trailer), {{"Type", nameOf("XRef")}, {"W", arrayOf({intOf(1), intOf(4), intOf(2)})}, {"Index", arrayOf(std::move(index))},
                                        {"Filter", nameOf("FlateDecode")}, {"Length", intOf(static_cast<int64_t>(packed.size()))}});
    out += std::to_string(num) + " 0 obj\n";
    Writer{out}.dict(trailer, 0);
    out += "\nstream\n" + packed + "\nendstream\nendobj\nstartxref\n" + std::to_string(at) + "\n%%EOF\n";
}

std::string idFrom(const std::string& bytes, uint64_t seed) {
    std::string id;
    for (const uint64_t h : {write::hash64(bytes, seed), write::hash64(bytes, ~seed)}) for (int k = 56; k >= 0; k -= 8) id.push_back(static_cast<char>(h >> k));
    return id;
}

std::string firstId(Document& doc) {
    const std::vector<Object> id = doc.list(doc.trailer()["ID"]);
    return id.empty() ? std::string() : id[0].text();
}

[[noreturn]] void tooLong() { throw Refused{"it takes too long, or too much memory"}; }

std::string saveBehind(Document& doc, const SaveOptions& options) {
    const auto& file = doc.file();
    if (doc.repaired()) throw Refused{"the file is damaged: only a new one can be made of it, not an addition to it"};
    if (options.password || options.ownerPassword) throw Refused{"the encryption cannot be changed by an addition to the file"};
    if (file.size() < 5 || std::string_view(reinterpret_cast<const char*>(file.data()), 5) != "%PDF-") throw Refused{"the file does not begin as a PDF: only a new one can be made of it"};
    std::string out(file.begin(), file.end());
    if (doc.changes().empty()) return out;
    if (out.back() != '\n') out.push_back('\n');
    std::map<int, Place> places;
    std::map<int, Object> changes(doc.changes().begin(), doc.changes().end());
    for (const auto& [num, o] : changes) {
        if (doc.budget.spent() || out.size() > kLargest) tooLong();
        const int gen = doc.generation(num);
        places[num] = {1, out.size(), 0};
        if (num == options.watch && options.watched) *options.watched = out.size();
        out += std::to_string(num) + ' ' + std::to_string(gen) + " obj\n";
        Writer w{out, {}, doc.crypt(), {num, gen}};
        if (o.isStream()) putStream(w, doc, o, doc.crypt());
        else w.put(o);
        out += "\nendobj\n";
    }
    const Dict& old = doc.trailer();
    const std::string changed = idFrom(out, 0xcbf29ce484222325ull), first = firstId(doc);
    Dict trailer = with(Dict(), {{"Root", old["Root"]}, {"Info", old["Info"]}, {"Encrypt", old["Encrypt"]}, {"Prev", intOf(static_cast<int64_t>(doc.xrefAt()))},
                                 {"ID", arrayOf({bytesOf(first.empty() ? changed : first), bytesOf(changed)})}});
    if (doc.xrefIsStream()) {
        const int num = doc.fresh();
        trailer = with(std::move(trailer), {{"Size", intOf(num + 1)}});
        putXrefStream(out, num, std::move(places), std::move(trailer));
        return out;
    }
    const size_t at = out.size();
    out += "xref\n";
    for (auto it = places.begin(); it != places.end();) {
        auto end = it;
        int count = 0;
        for (; end != places.end() && end->first == it->first + count; ++end) ++count;
        out += std::to_string(it->first) + ' ' + std::to_string(count) + '\n';
        for (; it != end; ++it) {
            char line[32];
            std::snprintf(line, sizeof line, "%010llu %05d n \n", static_cast<unsigned long long>(it->second.at), doc.generation(it->first) % 100000);
            out += line;
        }
    }
    out += "trailer\n";
    Writer{out}.dict(with(std::move(trailer), {{"Size", intOf(doc.fresh())}}), 0);
    out += "\nstartxref\n" + std::to_string(at) + "\n%%EOF\n";
    return out;
}

std::string saveWhole(Document& doc, const SaveOptions& options) {
    if (doc.repaired()) {   // its tree of pages may be what was damaged
        std::vector<int> all(doc.pages().size());
        for (size_t i = 0; i < all.size(); ++i) all[i] = static_cast<int>(i);
        if (!all.empty()) arrange(doc, all);
    }
    // The encryption: another, the one there was, or none.
    std::unique_ptr<Crypt> made;
    const Crypt* crypt = doc.crypt();
    Object encrypt = doc.whole(doc.trailer()["Encrypt"]);
    if (options.password || options.ownerPassword) {
        const std::string user = options.password.value_or(""), owner = options.ownerPassword.value_or("");
        crypt = nullptr;
        encrypt = {};
        if (!user.empty() || !owner.empty()) {
            Dict d;
            made = Crypt::make(user, owner, options.permissions, d);
            if (!made) throw Refused{"there are no random numbers to make a key of"};
            crypt = made.get();
            encrypt = Object::ofDict(std::move(d));
        }
    }

    std::string version = std::max(doc.version(), std::string(made ? "2.0" : "1.5"));
    if (version.size() != 3 || version[1] != '.') version = "1.7";
    std::string out = "%PDF-" + version + "\n%\xE2\xE3\xCF\xD3\n";

    std::unordered_map<int, int> numbers;
    std::vector<Ref> open;
    int last = 0;
    const auto number = [&](Ref r) {
        for (int i = 0; i < 32; ++i) {   // one that is itself a reference
            const Object o = doc.load(r);
            if (!o.isRef()) break;
            r = o.ref();
        }
        if (const auto it = numbers.find(r.num); it != numbers.end()) return it->second;
        const Object o = doc.load(r);
        // Nothing leads to a page that was taken out.
        const bool gone = o.isNull() || o.isRef() || (o.dict()["Type"].isName("Page") && doc.pageOf(r) < 0) || Writer::isSignature(o.dict());
        const int made = gone ? 0 : ++last;
        numbers[r.num] = made;
        if (made) open.push_back(r);
        return made;
    };
    Dict trailer;
    const auto lead = [&](const char* key) {
        const Object& o = doc.trailer()[key];
        if (o.isRef()) {
            if (const int n = number(o.ref())) trailer.add(key, refOf(n));
        }
    };
    lead("Root");
    if (!trailer.empty()) lead("Info");
    else throw Refused{"the document has no catalog"};

    std::map<int, Place> places;
    std::vector<std::pair<int, std::string>> waiting;   // for the next object stream
    std::vector<int> packs;
    const auto flush = [&] {
        if (waiting.empty()) return;
        std::string head, body;
        const int num = ++last;
        for (size_t i = 0; i < waiting.size(); ++i) {
            head += std::to_string(waiting[i].first) + ' ' + std::to_string(body.size()) + ' ';
            body += waiting[i].second + '\n';
            places[waiting[i].first] = {2, i, num};
        }
        const Object o = streamOf(with(Dict(), {{"Type", nameOf("ObjStm")}, {"N", intOf(static_cast<int64_t>(waiting.size()))}, {"First", intOf(static_cast<int64_t>(head.size()))}}), head + body);
        places[num] = {1, out.size(), 0};
        out += std::to_string(num) + " 0 obj\n";
        Writer w{out, {}, nullptr, {num, 0}};
        putStream(w, doc, o, crypt);
        out += "\nendobj\n";
        waiting.clear();
    };
    for (size_t i = 0; i < open.size(); ++i) {
        if (doc.budget.spent() || out.size() > kLargest) tooLong();
        const Ref r = open[i];
        const int num = numbers[r.num];
        const Object o = doc.load(r);
        if (o.isStream()) {
            places[num] = {1, out.size(), 0};
            out += std::to_string(num) + " 0 obj\n";
            Writer w{out, number, crypt, {num, 0}, options.scrub, true};
            putStream(w, doc, o, crypt);
            out += "\nendobj\n";
        } else {
            std::string text;
            Writer w{text, number, nullptr, {num, 0}, options.scrub, true};
            w.put(o);
            waiting.emplace_back(num, std::move(text));
            if (waiting.size() >= kPack) flush();
        }
    }
    flush();
    std::string first = firstId(doc);
    const std::string id = idFrom(out, 0xcbf29ce484222325ull);
    if (first.empty() && crypt != doc.crypt()) first = id;   // else a key may have been made without one
    if (crypt) {
        const int num = ++last;
        places[num] = {1, out.size(), 0};
        out += std::to_string(num) + " 0 obj\n";
        Writer{out}.put(encrypt);
        out += "\nendobj\n";
        trailer.add("Encrypt", refOf(num));
    }
    trailer.add("ID", arrayOf({bytesOf(first.empty() && !crypt ? id : first), bytesOf(id)}));
    const int xref = ++last;
    trailer.add("Size", intOf(xref + 1));
    trailer.settle();
    putXrefStream(out, xref, std::move(places), std::move(trailer));
    return out;
}

} // namespace

void append(std::string& out, const Object& o) { Writer{out}.put(o); }

std::string save(Document& doc, const SaveOptions& options) {
    if (options.incremental && options.scrub) throw Refused{"what was redacted would still be in the file: it has to be a new one"};
    return options.incremental ? saveBehind(doc, options) : saveWhole(doc, options);
}

} // namespace bro::pdf::edit
