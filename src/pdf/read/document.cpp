#include "pdf/read/document.h"

#include "pdf/read/font.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::pdf::read {

namespace {

constexpr size_t kMostObjects = 2'000'000;
constexpr size_t kMostPages = 200'000;
constexpr size_t kLargestStream = size_t{256} << 20;

/// Where `what` is within [from, to), or `to`.
size_t find(const uint8_t* data, size_t from, size_t to, std::string_view what) {
    if (from >= to) return to;
    const std::string_view all(reinterpret_cast<const char*>(data) + from, to - from);
    const size_t at = all.find(what);
    return at == std::string_view::npos ? to : from + at;
}

bool numbersToRect(const std::vector<double>& n, gfx::Rect& out) {
    if (n.size() < 4) return false;
    const auto f = [](double v) { return static_cast<float>(std::clamp(v, -1e6, 1e6)); };
    const gfx::Rect r = gfx::Rect{f(n[0]), f(n[1]), f(n[2]), f(n[3])}.sorted();
    if (r.width() < 0.01f || r.height() < 0.01f) return false;
    out = r;
    return true;
}

} // namespace

gfx::Matrix Page::toTopLeft() const {
    const float u = unit;
    switch (rotate) {
    case 90: return {0, u, u, 0, -box.top * u, -box.left * u};
    case 180: return {-u, 0, 0, u, box.right * u, -box.top * u};
    case 270: return {0, -u, -u, 0, box.bottom * u, box.right * u};
    default: return {u, 0, 0, -u, -box.left * u, box.bottom * u};
    }
}

Document::Document(std::shared_ptr<const void> keep, std::span<const uint8_t> file) : keep_(std::move(keep)), file_(file), data_(file.data()), size_(file.size()) {}
Document::~Document() = default;

std::unique_ptr<Document> Document::open(std::shared_ptr<const Bytes> file, const std::string& password, std::string& why, bool& locked) {
    const std::span<const uint8_t> all(file->data(), file->size());
    return open(std::move(file), all, password, why, locked);
}

std::unique_ptr<Document> Document::open(std::shared_ptr<const void> keep, std::span<const uint8_t> file, const std::string& password, std::string& why, bool& locked) {
    return begin(std::unique_ptr<Document>(new Document(std::move(keep), file)), password, why, locked);
}

std::unique_ptr<Document> Document::before(size_t end) const {
    std::unique_ptr<Document> d(new Document(keep_, file_.first(std::min(end, size_))));
    d->shared_ = crypt_;
    std::string why;
    bool locked = false;
    return begin(std::move(d), "", why, locked);
}

std::vector<int> Document::writtenSince(size_t end) const {
    const auto later = [&](const Entry& e) { return e.kind == Entry::Plain && base_ + e.at >= end; };
    std::vector<int> out;
    for (const auto& [num, e] : entries_) {
        bool is = later(e);
        if (e.kind == Entry::Packed && e.at <= 0x7FFFFFFF)
            if (const auto it = entries_.find(static_cast<int>(e.at)); it != entries_.end()) is = later(it->second);
        if (is) out.push_back(num);
    }
    return out;
}

std::unique_ptr<Document> Document::begin(std::unique_ptr<Document> d, const std::string& password, std::string& why, bool& locked) {
    locked = false;
    d->budget.begin(60, uint64_t{1} << 30);
    const size_t head = find(d->data_, 0, std::min<size_t>(d->size_, 4096), "%PDF-");
    if (head < std::min<size_t>(d->size_, 4096)) {
        d->base_ = head;
        for (size_t i = head + 5; i < d->size_ && i < head + 8; ++i) {
            const char c = static_cast<char>(d->data_[i]);
            if ((c < '0' || c > '9') && c != '.') break;
            d->version_.push_back(c);
        }
    }
    const auto rooted = [&] {
        d->catalog_ = d->at(d->trailer_, "Root");
        return d->catalog_.isDict() && !d->at(d->catalog_, "Pages").isNull();
    };
    if (!d->readXrefs() || (!d->trailer_.has("Encrypt") && !rooted())) d->repair();
    if (!d->unlock(password, why, locked)) return nullptr;
    if (!rooted() && !d->repaired_) {
        d->repair();
        rooted();
    }
    if (!d->catalog_.isDict() && d->pages().empty()) {
        why = head < std::min<size_t>(d->size_, 4096) ? "the PDF is damaged beyond repair: it has no pages" : "this is not a PDF";
        return nullptr;
    }
    if (const Object v = d->at(d->catalog_, "Version"); v.isName() && v.text() > d->version_) d->version_ = v.text();
    return d;
}

void Document::problem(const std::string& what) {
    if (problems_.size() < 50 && std::find(problems_.begin(), problems_.end(), what) == problems_.end()) problems_.push_back(what);
}

// ---- Cross-references ------------------------------------------------------

void Document::enter(int num, const Entry& e) {
    if (num >= 0 && entries_.size() < kMostObjects) entries_.try_emplace(num, e);   // the newest comes first
}

bool Document::readXrefs() {
    const size_t tail = size_ > 4096 ? size_ - 4096 : 0;
    const std::string_view end(reinterpret_cast<const char*>(data_) + tail, size_ - tail);
    const size_t start = end.rfind("startxref");
    if (start == std::string_view::npos) return false;
    Parser p(data_, size_, tail + start + 9, false);
    const Object at = p.next();
    if (!at.isInt() || at.number() < 0) return false;
    std::vector<size_t> next{static_cast<size_t>(at.number())};
    xrefAt_ = next[0];
    xrefIsStream_ = base_ + xrefAt_ < size_ && data_[base_ + xrefAt_] != 'x' && !Parser(data_, size_, base_ + xrefAt_, false).next().isKeyword("xref");
    std::unordered_set<size_t> seen;
    bool first = true;
    while (!next.empty()) {
        const size_t where = next.back();
        next.pop_back();
        if (!seen.insert(where).second) continue;
        if (seen.size() > 4096 || budget.spent()) break;
        if (!readSection(where, trailer_, !first, next)) return false;
        first = false;
    }
    return trailer_.has("Root");
}

bool Document::readSection(size_t where, Dict& trailer, bool haveFirst, std::vector<size_t>& next) {
    if (where > size_ || base_ + where >= size_) return false;
    Parser p(data_, size_, base_ + where, false);
    const Object head = p.next();
    Object dict;
    if (head.isKeyword("xref")) {
        if (!readTable(p)) return false;
        Parser t(data_, size_, p.at);
        dict = t.next();
        if (!dict.isDict()) return false;
    } else if (head.isInt()) {
        Ref id;
        if (!readAt(base_ + where, id, dict, false) || !dict.isStream() || !readXrefStream(dict)) return false;
    } else {
        return false;
    }
    const Dict& d = dict.dict();
    if (!haveFirst) trailer = d;
    // Taken from the back: the hybrid file's stream goes before the older section.
    if (d["Prev"].isNumber() && d["Prev"].number() >= 0) next.push_back(static_cast<size_t>(d["Prev"].number()));
    if (d["XRefStm"].isNumber() && d["XRefStm"].number() >= 0) next.push_back(static_cast<size_t>(d["XRefStm"].number()));
    return true;
}

bool Document::readTable(Parser& p) {
    for (;;) {
        const Object a = p.next();
        if (a.isKeyword("trailer")) return true;
        const Object b = p.next();
        if (!a.isInt() || !b.isInt()) return false;
        int num = a.integer();
        const int count = b.integer();
        for (int i = 0; i < count; ++i, ++num) {
            const size_t before = p.at;
            const Object at = p.next(), gen = p.next(), kind = p.next();
            if (!at.isInt() || !gen.isInt()) {   // fewer than it says
                p.at = before;
                break;
            }
            if (i == 0 && num == 1 && kind.isKeyword("f") && gen.integer() == 65535) num = 0;   // counted from one by mistake
            if (kind.isKeyword("n")) enter(num, {Entry::Plain, gen.integer(), static_cast<uint64_t>(std::max(0.0, at.number()))});
            else if (kind.isKeyword("f")) enter(num, {});
            else return false;
            if (num == 0x7FFFFFFF || (!(i & 4095) && budget.spent())) return false;
        }
    }
}

bool Document::readXrefStream(const Object& stream) {
    const Dict& d = stream.dict();
    const std::vector<double> w = numbers(d["W"]);
    if (w.size() < 3) return false;
    size_t widths[3];
    for (size_t i = 0; i < 3; ++i) widths[i] = static_cast<size_t>(std::clamp(w[i], 0.0, 8.0));
    const size_t row = widths[0] + widths[1] + widths[2];
    if (!row) return false;
    std::vector<double> index = numbers(d["Index"]);
    if (index.size() < 2) index = {0, at(d, "Size").number()};
    const Bytes b = bytes(stream);
    size_t p = 0;
    for (size_t s = 0; s + 1 < index.size(); s += 2) {
        const double from = index[s], count = index[s + 1];
        for (double i = 0; i < count && p + row <= b.size(); ++i, p += row) {
            uint64_t v[3] = {1, 0, 0};
            size_t q = p;
            for (size_t k = 0; k < 3; ++k) {
                if (widths[k]) v[k] = 0;
                for (size_t n = 0; n < widths[k]; ++n) v[k] = v[k] << 8 | b[q++];
            }
            if (from + i < 0 || from + i > 2147483646.0) continue;
            const int num = static_cast<int>(from + i);
            if (v[0] == 1) enter(num, {Entry::Plain, static_cast<int>(v[2] & 0xFFFF), v[1]});
            else if (v[0] == 2) enter(num, {Entry::Packed, static_cast<int>(v[2] & 0x7FFFFFFF), v[1]});
            else enter(num, {});
        }
    }
    return true;
}

/// Every "1 0 obj" there is in the file, the last of each number, and what
/// the object streams among them hold.
void Document::repair() {
    if (repaired_) return;
    repaired_ = true;
    problem("the cross-references are damaged: they were made anew from the objects found");
    base_ = 0;
    entries_.clear();
    objects_.clear();
    packs_.clear();   // pages() sees to its own list: one that was handed out stays as it is
    Dict trailer = trailer_;
    std::vector<int> packed;
    const auto digit = [&](size_t i) { return data_[i] >= '0' && data_[i] <= '9'; };
    for (size_t p = 0; (p = find(data_, p, size_, "obj")) < size_; p += 3) {
        size_t q = p;
        const auto spaces = [&] {
            const size_t from = q;
            while (q > 0 && isSpace(data_[q - 1]) && from - q < 32) --q;
            return q < from;
        };
        const auto number = [&](double& v) {
            const size_t from = q;
            while (q > 0 && digit(q - 1) && from - q < 10) --q;
            v = 0;
            for (size_t i = q; i < from; ++i) v = v * 10 + (data_[i] - '0');
            return q < from;
        };
        double num = 0, gen = 0;
        spaces();
        if (!number(gen) || !spaces() || !number(num) || num > 2147483646.0) continue;
        if (entries_.size() < kMostObjects) entries_[static_cast<int>(num)] = {Entry::Plain, static_cast<int>(std::min(gen, 65535.0)), q};
        // What kind it is shows in its first bytes.
        const std::string_view start(reinterpret_cast<const char*>(data_) + p, std::min<size_t>(size_ - p, 400));
        const std::string_view here = start.substr(0, start.find("stream"));
        if (here.find("/ObjStm") != std::string_view::npos) packed.push_back(static_cast<int>(num));
        else if (here.find("/XRef") != std::string_view::npos || here.find("/Catalog") != std::string_view::npos) {
            Parser in(data_, size_, p + 3);
            const Object o = in.next();
            if (o.dict()["Type"].isName("Catalog")) {
                if (!trailer.has("Root")) {
                    trailer.add("Root", Object::ofRef(static_cast<int>(num), static_cast<int>(gen)));
                    trailer.settle();
                }
            } else if (o.dict().has("Root")) {
                trailer = o.dict();
            }
        }
        if (budget.spent()) break;
    }
    for (size_t p = 0; (p = find(data_, p, size_, "trailer")) < size_ && !budget.spent();) {
        p += 7;
        Parser in(data_, size_, p);
        const Object o = in.next();
        if (!o.dict().has("Root")) continue;
        Dict merged = trailer;
        for (const auto& [k, v] : o.dict().entries()) merged.add(k, v);
        merged.settle();
        trailer = std::move(merged);
    }
    trailer_ = std::move(trailer);
    if (trailer_.has("Encrypt") && !crypt_) {   // object streams cannot be read yet: unlock() returns to them
        for (const int num : packed) packs_.push_back(std::make_shared<Pack>(Pack{num, nullptr, {}}));
        return;
    }
    for (const int num : packed)
        if (const auto p = pack(num))
            for (size_t i = 0; i < p->objects.size(); ++i)
                enter(p->objects[i].first, {Entry::Packed, static_cast<int>(i), static_cast<uint64_t>(num)});
    if (!at(trailer_, "Root").isDict()) {
        for (const auto& [num, e] : std::unordered_map<int, Entry>(entries_)) {
            if (budget.spent()) break;
            if (!load({num, e.gen}).dict()["Type"].isName("Catalog")) continue;
            trailer_.add("Root", Object::ofRef(num, e.gen));
            trailer_.settle();
            break;
        }
    }
}

bool Document::unlock(const std::string& password, std::string& why, bool& locked) {
    const Object& sealed = trailer_["Encrypt"];
    if (sealed.isNull()) return true;
    cryptNum_ = sealed.ref().num;
    const Object dict = whole(sealed);
    if (!dict.isDict()) return true;
    const Object id = whole(trailer_["ID"]);
    const Object half = id.items().empty() ? Object() : id.items()[0];
    crypt_ = shared_;
    if (!crypt_) crypt_ = Crypt::open(dict.dict(), half.text(), password, locked);
    if (!crypt_) {
        why = !locked ? "it is encrypted in a way that is not known" : password.empty() ? "it needs a password" : "the password is wrong";
        return false;
    }
    objects_.clear();
    const auto waiting = std::move(packs_);
    packs_.clear();
    if (repaired_)
        for (const auto& w : waiting)
            if (const auto p = pack(w->num))
                for (size_t i = 0; i < p->objects.size(); ++i)
                    enter(p->objects[i].first, {Entry::Packed, static_cast<int>(i), static_cast<uint64_t>(w->num)});
    return true;
}

// ---- Objects ---------------------------------------------------------------

int Document::fresh() {
    if (!next_) {
        next_ = std::max(1, at(trailer_, "Size").integer());
        for (const auto& [num, e] : entries_) next_ = std::max(next_, std::min(num, 2147483600) + 1);
    }
    return next_++;
}

void Document::put(int num, Object o) {
    if (num == trailer_["Root"].ref().num) catalog_ = o;
    changes_[num] = std::move(o);
    forget();
}

void Document::putTrailer(const std::string& key, Object o) {
    trailer_.add(key, std::move(o));
    trailer_.settle();
}

Object Document::load(Ref r) {
    if (const auto it = changes_.find(r.num); it != changes_.end()) return it->second;
    if (const auto it = objects_.find(r.num); it != objects_.end()) return it->second;
    if (!loading_.insert(r.num).second) return {};   // it needs itself
    struct Done {
        std::unordered_set<int>& set;
        int num;
        ~Done() { set.erase(num); }
    } done{loading_, r.num};
    if (loading_.size() > 100) return {};
    Object out;
    for (int attempt = 0; attempt < 2; ++attempt) {
        const auto it = entries_.find(r.num);
        if (it == entries_.end() || it->second.kind == Entry::Free) break;
        const Entry e = it->second;
        if (e.kind == Entry::Packed) {
            const auto p = pack(static_cast<int>(std::min<uint64_t>(e.at, 0x7FFFFFFF)));
            size_t i = static_cast<size_t>(e.gen);
            if (p && (i >= p->objects.size() || p->objects[i].first != r.num))
                for (i = 0; i < p->objects.size() && p->objects[i].first != r.num;) ++i;
            if (p && i < p->objects.size()) {
                Parser in(p->bytes->data(), p->bytes->size(), p->objects[i].second);
                out = in.next();
                break;
            }
        } else {
            Ref id;
            if (e.at < size_ && readAt(base_ + static_cast<size_t>(e.at), id, out, r.num != cryptNum_) && id.num == r.num) break;
            out = {};
        }
        if (repaired_) break;
        repair();
    }
    if (out.kind() == Object::Kind::Keyword || out.kind() == Object::Kind::End) out = {};
    if (objects_.size() > 100'000) objects_.clear();
    objects_[r.num] = out;
    return out;
}

Object Document::resolve(const Object& o) {
    Object v = o;
    for (int i = 0; v.isRef(); ++i) {
        if (i == 32) return {};
        v = load(v.ref());
    }
    return v;
}

std::vector<Object> Document::list(const Object& array) {
    const Object a = resolve(array);
    std::vector<Object> out;
    out.reserve(a.items().size());
    for (const Object& o : a.items()) out.push_back(resolve(o));
    return out;
}

std::vector<double> Document::numbers(const Object& array) {
    const Object a = resolve(array);
    std::vector<double> out;
    out.reserve(a.items().size());
    for (const Object& o : a.items()) out.push_back(resolve(o).number());
    return out;
}

Object Document::whole(const Object& o, int depth) {
    const Object v = resolve(o);
    if (depth <= 0) return v;
    if (v.isArray() && v.items().size() < 4096) {
        std::vector<Object> items;
        for (const Object& i : v.items()) items.push_back(whole(i, depth - 1));
        return Object::ofArray(std::move(items));
    }
    if (v.isDict() && v.dict().entries().size() < 256) {
        Dict d;
        for (const auto& [k, i] : v.dict().entries()) d.add(k, whole(i, depth - 1));
        d.settle();
        return Object::ofDict(std::move(d));
    }
    return v;
}

bool Document::readAt(size_t where, Ref& id, Object& out, bool sealed) {
    if (where >= size_) return false;
    Parser head(data_, size_, where, false);
    const Object num = head.next(), gen = head.next(), word = head.next();
    if (!num.isInt() || !gen.isInt()) return false;
    if (!word.isKeyword("obj")) {
        // "1 0 obj<<" is two words; "1 0 obj5" is not.
        if (word.kind() != Object::Kind::Keyword || word.text().compare(0, 3, "obj") != 0) return false;
        head.at -= word.text().size() - 3;
    }
    id = {num.integer(), gen.integer()};
    Parser in(data_, size_, head.at);
    out = in.next();
    if (out.isKeyword("endobj")) {
        out = {};
        return true;
    }
    if (!out.isDict()) {
        if (sealed && crypt_) out = unsealed(out, id, 0);
        return true;
    }
    const bool plain = !sealed || out.dict()["Type"].isName("XRef");
    if (!plain && crypt_) out = unsealed(out, id, 0);
    in.skipSpace();
    if (size_ - in.at >= 6 && !std::memcmp(data_ + in.at, "stream", 6)) out = readStream(in.at + 6, out, id, !plain);
    return true;
}

Object Document::readStream(size_t p, Object dict, Ref id, bool sealed) {
    while (p < size_ && (data_[p] == ' ' || data_[p] == '\t')) ++p;
    if (p < size_ && data_[p] == '\r') ++p;
    if (p < size_ && data_[p] == '\n') ++p;
    StreamBody b;
    b.dict = dict.dict();
    b.id = id;
    b.sealed = sealed && crypt_;
    b.data = data_ + p;
    const double length = at(b.dict, "Length").number(-1);
    if (length >= 0 && length <= static_cast<double>(size_ - p)) {
        b.size = static_cast<size_t>(length);
        size_t q = p + b.size;
        while (q < size_ && isSpace(data_[q]) && q < p + b.size + 16) ++q;
        if (size_ - q >= 9 && !std::memcmp(data_ + q, "endstream", 9)) return Object::ofStream(std::move(b));
    }
    size_t end = find(data_, p, size_, "endstream");
    if (end == size_) end = find(data_, p, size_, "endobj");
    if (end < size_ && end > p && data_[end - 1] == '\n') --end;
    if (end < size_ && end > p && data_[end - 1] == '\r') --end;
    b.size = end - p;
    return Object::ofStream(std::move(b));
}

Object Document::unsealed(const Object& o, Ref id, int depth) {
    if (depth > 64) return o;
    if (o.isString()) {
        std::string s = o.text();
        crypt_->string(s, id);
        return Object::ofText(Object::Kind::String, std::move(s));
    }
    if (o.isArray()) {
        std::vector<Object> items;
        items.reserve(o.items().size());
        for (const Object& i : o.items()) items.push_back(unsealed(i, id, depth + 1));
        return Object::ofArray(std::move(items));
    }
    if (o.isDict()) {
        Dict d;
        for (const auto& [k, v] : o.dict().entries()) d.add(k, unsealed(v, id, depth + 1));
        return Object::ofDict(std::move(d));
    }
    return o;
}

std::shared_ptr<const Document::Pack> Document::pack(int num) {
    for (const auto& p : packs_) if (p->num == num && p->bytes) return p;
    const Object stream = load({num, 0});
    if (!stream.isStream()) return nullptr;
    auto p = std::make_shared<Pack>();
    p->num = num;
    p->bytes = std::make_shared<const Bytes>(bytes(stream));
    const double n = at(stream, "N").number(), first = at(stream, "First").number();
    if (first < 0 || first > static_cast<double>(p->bytes->size())) return nullptr;
    Parser in(p->bytes->data(), static_cast<size_t>(first), 0, false);
    for (double i = 0; i < n && p->objects.size() < kMostObjects; ++i) {
        const Object id = in.next(), where = in.next();
        if (!id.isInt() || !where.isInt() || where.number() < 0) break;
        p->objects.emplace_back(id.integer(), static_cast<size_t>(first + where.number()));
    }
    // Those read last, up to 16 of them and 64 MB beside this one.
    size_t held = 0, keep = 0;
    while (keep < packs_.size() && keep < 15) {
        const auto& old = packs_[packs_.size() - 1 - keep];
        held += old->bytes ? old->bytes->size() : 0;
        if (held > size_t{64} << 20) break;
        ++keep;
    }
    packs_.erase(packs_.begin(), packs_.end() - static_cast<std::ptrdiff_t>(keep));
    packs_.push_back(p);
    return p;
}

// ---- Streams ---------------------------------------------------------------

Bytes Document::stored(const Object& stream) {
    const StreamBody* b = stream.stream();
    if (!b) return {};
    if (!b->sealed) return Bytes(b->data, b->data + b->size);
    std::string own;
    const Object filter = at(b->dict, "Filter"), params = at(b->dict, "DecodeParms");
    if (filter.isName("Crypt") || (!filter.items().empty() && resolve(filter.items()[0]).isName("Crypt"))) {
        const Object p = params.isArray() && !params.items().empty() ? resolve(params.items()[0]) : params;
        own = p.dict().has("Name") ? at(p, "Name").text() : "Identity";
    }
    const Object type = at(b->dict, "Type");
    if (type.isName("Metadata") && !crypt_->sealsMetadata()) return Bytes(b->data, b->data + b->size);
    return crypt_->stream(b->data, b->size, b->id, own, type.isName("EmbeddedFile"));
}

Decoded Document::decode(const Object& stream) {
    Decoded out;
    const StreamBody* b = stream.stream();
    if (!b || budget.spent()) return out;
    const auto either = [&](std::string_view a, std::string_view z) { return b->dict.has(a) ? resolve(b->dict[a]) : resolve(b->dict[z]); };
    const Object filter = either("Filter", "F"), params = either("DecodeParms", "DP");
    std::vector<Object> filters, given;
    if (filter.isName()) {
        filters = {filter};
        given = {params.isArray() && !params.items().empty() ? resolve(params.items()[0]) : params};
    } else {
        filters = list(filter);
        given = list(params);
        if (params.isDict() && filters.size() == 1) given = {params};
    }
    if (filters.size() > 10) filters.resize(10);
    given.resize(filters.size());

    if (b->sealed || filters.empty()) out.bytes = stored(stream);
    bool raw = !b->sealed && !filters.empty();   // the first filter reads the file itself
    for (size_t i = 0; i < filters.size(); ++i) {
        const std::string& name = filters[i].text();
        const Object& p = given[i];
        const Bytes in = raw ? Bytes() : std::move(out.bytes);
        const uint8_t* data = raw ? b->data : in.data();
        const size_t size = raw ? b->size : in.size();
        raw = false;
        out.bytes = {};
        const size_t cap = static_cast<size_t>(std::min<uint64_t>(budget.left(), kLargestStream));
        if (name == "FlateDecode" || name == "Fl" || name == "LZWDecode" || name == "LZW") {
            if (name[0] == 'F') {
                if (!inflate(data, size, cap, out.bytes)) problem("a compressed stream is damaged: what could be read of it is used");
            } else {
                lzwDecode(data, size, at(p, "EarlyChange").integer(1) != 0, cap, out.bytes);
            }
            unpredict(out.bytes, at(p, "Predictor").integer(1), at(p, "Colors").integer(1), at(p, "BitsPerComponent").integer(8), at(p, "Columns").integer(1));
        } else if (name == "ASCII85Decode" || name == "A85") {
            ascii85Decode(data, size, cap, out.bytes);
        } else if (name == "ASCIIHexDecode" || name == "AHx") {
            asciiHexDecode(data, size, cap, out.bytes);
        } else if (name == "RunLengthDecode" || name == "RL") {
            runLengthDecode(data, size, cap, out.bytes);
        } else if (name == "CCITTFaxDecode" || name == "CCF") {
            FaxParams f;
            f.k = at(p, "K").integer(0);
            f.columns = at(p, "Columns").integer(1728);
            f.rows = std::max(0, at(p, "Rows").integer(0));
            if (!f.rows) f.rows = std::max(0, either("Height", "H").integer(0));
            f.byteAlign = at(p, "EncodedByteAlign").boolean();
            f.blackIs1 = at(p, "BlackIs1").boolean();
            f.endOfLine = at(p, "EndOfLine").boolean();
            f.endOfBlock = at(p, "EndOfBlock").boolean(true);
            faxDecode(data, size, f, cap, out.bytes);
        } else if (name == "JBIG2Decode") {
            const Object globals = at(p, "JBIG2Globals");
            const Bytes shared = globals.isStream() ? bytes(globals) : Bytes();
            std::string why;
            jbig2Decode(data, size, shared, std::max(0, either("Width", "W").integer()), std::max(0, either("Height", "H").integer()), budget, out.bytes, why);
            if (!why.empty()) problem("part of a JBIG2 image could not be read: " + why);
            for (uint8_t& v : out.bytes) v = static_cast<uint8_t>(~v);   // black is 0
        } else if (name == "DCTDecode" || name == "DCT" || name == "JPXDecode") {
            out.bytes.assign(data, data + size);
            out.image = name[0] == 'J' ? "JPXDecode" : "DCTDecode";
            break;
        } else if (name == "Crypt") {
            out.bytes.assign(data, data + size);
        } else {
            problem("a stream's filter is not known: " + name);
            return {};
        }
        budget.take(out.bytes.size());
    }
    return out;
}

// ---- Pages -----------------------------------------------------------------

void Document::walk(const Object& node, Ref ref, Page page, int depth, std::unordered_set<int>& seen) {
    if (depth > 64 || pages_.size() >= kMostPages || budget.spent() || !node.isDict()) return;
    if (ref.num && !seen.insert(ref.num).second) return;
    const Dict& d = node.dict();
    gfx::Rect r;
    if (d.has("MediaBox") && numbersToRect(numbers(d["MediaBox"]), r)) page.box = r;
    // Both are inherited apart from one another: the crop box travels in the dictionary.
    Object crop = d.has("CropBox") ? d["CropBox"] : page.dict.dict()["CropBox"];
    if (d.has("Rotate")) page.rotate = ((static_cast<int>(std::lround(at(d, "Rotate").integer() / 90.0)) % 4 + 4) % 4) * 90;
    if (d.has("Resources")) page.resources = at(d, "Resources");
    if (at(d, "Kids").isArray()) {
        Dict carried;
        if (!crop.isNull()) carried.add("CropBox", crop);
        page.dict = Object::ofDict(std::move(carried));
        const Object kids = at(d, "Kids");
        for (const Object& k : kids.items()) walk(resolve(k), k.ref(), page, depth + 1, seen);
        return;
    }
    if (numbersToRect(numbers(crop), r)) {
        r = r.intersect(page.box);
        if (r.width() > 0.01f && r.height() > 0.01f) page.box = r;
    }
    page.unit = static_cast<float>(std::clamp(at(d, "UserUnit").number(1), 0.01, 1000.0));
    page.dict = node;
    page.ref = ref;
    if (ref.num) pageNumbers_.emplace(ref.num, static_cast<int>(pages_.size()));
    pages_.push_back(std::move(page));
}

const std::vector<Page>& Document::pages() {
    if (walked_) return pages_;
    walked_ = true;
    Page start;
    start.box = {0, 0, 612, 792};
    std::unordered_set<int> seen;
    for (bool again = true; again;) {   // once more when the file had to be repaired on the way
        const bool before = repaired_;
        pages_.clear();
        pageNumbers_.clear();
        seen.clear();
        if (const Object root = at(trailer_, "Root"); root.isDict()) catalog_ = root;
        const Object tree = at(catalog_, "Pages");
        walk(tree, catalog_.dict()["Pages"].ref(), start, 0, seen);
        const Object kids = at(tree, "Kids");
        if (kids.isArray() && kids.items().empty()) return pages_;   // it has none, and says so
        if (pages_.empty() && !repaired_) repair();
        again = repaired_ != before;
    }
    if (pages_.empty()) {   // the tree is broken: the pages themselves, as they were numbered
        std::vector<int> all;
        for (const auto& [num, e] : entries_) if (e.kind != Entry::Free) all.push_back(num);
        std::sort(all.begin(), all.end());
        for (const int num : all) {
            if (budget.spent()) break;
            const Object o = load({num, 0});
            if (o.isDict() && o.dict()["Type"].isName("Page")) walk(o, {num, 0}, start, 0, seen);
        }
    }
    return pages_;
}

int Document::pageOf(Ref r) {
    pages();
    const auto it = pageNumbers_.find(r.num);
    return it == pageNumbers_.end() ? -1 : it->second;
}

} // namespace bro::pdf::read
