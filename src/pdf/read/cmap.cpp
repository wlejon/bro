#include "pdf/read/cmap.h"

#include <algorithm>

namespace bro::pdf::read {

namespace {

constexpr size_t kMostTexts = 200'000;

uint32_t codeOf(const std::string& s) {
    uint32_t v = 0;
    for (size_t i = 0; i < s.size() && i < 4; ++i) v = v << 8 | static_cast<uint8_t>(s[i]);
    return v;
}

std::u32string utf16(const std::string& s) {
    std::u32string out;
    if (s.size() == 1) return std::u32string(1, static_cast<uint8_t>(s[0]));
    for (size_t i = 0; i + 1 < s.size() && out.size() < 64; i += 2) {
        char32_t c = codeOf(s.substr(i, 2));
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < s.size()) {
            const char32_t low = codeOf(s.substr(i + 2, 2));
            if (low >= 0xDC00 && low < 0xE000) {
                c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                i += 2;
            }
        }
        out.push_back(c);
    }
    return out;
}

} // namespace

std::shared_ptr<const CMap> CMap::load(Document& doc, const Object& object, int depth) {
    const Object o = doc.resolve(object);
    if (depth > 5) return nullptr;
    auto m = std::make_shared<CMap>();
    if (o.isName()) {
        const std::string& n = o.text();
        m->vertical = n.size() >= 2 && n.compare(n.size() - 2, 2, "-V") == 0;
        if (n == "Identity-H" || n == "Identity-V") {
            m->identity = true;
            m->spaces_ = {{2, 0, 0xFFFF}};
            return m;
        }
        if (n.compare(0, 3, "Uni") != 0) return nullptr;
        if (n.find("UTF32") != std::string::npos) m->unicode = Unicode::Utf32;
        else if (n.find("UTF8") != std::string::npos) m->unicode = Unicode::Utf8;
        else m->unicode = Unicode::Utf16;
        return m;
    }
    if (!o.isStream()) return nullptr;
    if (const Object base = doc.at(o, "UseCMap"); !base.isNull()) m->base_ = load(doc, base, depth + 1);
    m->read(doc, doc.bytes(o), depth);
    if (doc.at(o, "WMode").integer() == 1) m->vertical = true;
    std::stable_sort(m->ranges_.begin(), m->ranges_.end(), [](const Range& a, const Range& b) { return a.low < b.low; });
    if (m->base_ && m->spaces_.empty()) {
        m->spaces_ = m->base_->spaces_;
        m->unicode = m->base_->unicode;
    }
    return m;
}

void CMap::read(Document& doc, const Bytes& b, int depth) {
    Parser in(b.data(), b.size(), 0, false);
    std::vector<Object> stack;
    for (;;) {
        Object o = in.next();
        if (o.kind() == Object::Kind::End || doc.budget.spent()) return;
        if (o.kind() != Object::Kind::Keyword) {
            stack.push_back(std::move(o));
            if (stack.size() > 100'000) return;
            continue;
        }
        const std::string& word = o.text();
        const auto at = [&](size_t i) -> const Object& { return stack[i]; };
        if (word == "usecmap" && !stack.empty()) {
            if (!base_) base_ = load(doc, stack.back(), depth + 1);
        } else if (word == "def" && stack.size() >= 2 && at(stack.size() - 2).isName("WMode")) {
            vertical = stack.back().integer() == 1;
        } else if (word == "endcodespacerange") {
            for (size_t i = 0; i + 1 < stack.size() && spaces_.size() < 1000; i += 2) {
                if (!at(i).isString() || !at(i + 1).isString()) continue;
                const int n = static_cast<int>(std::min<size_t>(at(i).text().size(), 4));
                if (n) spaces_.push_back({n, codeOf(at(i).text()), codeOf(at(i + 1).text())});
            }
        } else if (word == "endcidrange") {
            for (size_t i = 0; i + 2 < stack.size() && ranges_.size() < kMostTexts; i += 3)
                ranges_.push_back({codeOf(at(i).text()), codeOf(at(i + 1).text()), static_cast<uint32_t>(std::max(0, at(i + 2).integer()))});
        } else if (word == "endcidchar") {
            for (size_t i = 0; i + 1 < stack.size() && ranges_.size() < kMostTexts; i += 2)
                ranges_.push_back({codeOf(at(i).text()), codeOf(at(i).text()), static_cast<uint32_t>(std::max(0, at(i + 1).integer()))});
        } else if (word == "endbfchar") {
            for (size_t i = 0; i + 1 < stack.size() && texts_.size() < kMostTexts; i += 2)
                if (at(i + 1).isString()) texts_[codeOf(at(i).text())] = utf16(at(i + 1).text());
        } else if (word == "endbfrange") {
            for (size_t i = 0; i + 2 < stack.size(); i += 3) {
                const uint32_t low = codeOf(at(i).text()), high = codeOf(at(i + 1).text());
                if (high < low) continue;
                const Object& to = at(i + 2);
                if (to.isArray()) {
                    for (uint32_t k = 0; k <= high - low && k < to.items().size() && texts_.size() < kMostTexts; ++k)
                        texts_[low + k] = utf16(to.items()[k].text());
                } else if (to.isString()) {
                    std::u32string s = utf16(to.text());
                    if (s.empty()) continue;
                    for (uint32_t k = 0; k <= high - low && k < 0x10000 && texts_.size() < kMostTexts; ++k) {
                        texts_[low + k] = s;
                        ++s.back();
                    }
                }
            }
        }
        stack.clear();   // whatever word it is takes what stood before it
    }
}

uint32_t CMap::next(const std::string& s, size_t& at, int& length) const {
    const auto byte = [&](size_t i) { return at + i < s.size() ? static_cast<uint32_t>(static_cast<uint8_t>(s[at + i])) : 0u; };
    length = 0;
    if (unicode == Unicode::Utf32) length = 4;
    else if (unicode == Unicode::Utf16) length = byte(0) >= 0xD8 && byte(0) < 0xDC ? 4 : 2;
    else if (unicode == Unicode::Utf8) length = byte(0) < 0x80 ? 1 : byte(0) < 0xE0 ? 2 : byte(0) < 0xF0 ? 3 : 4;
    uint32_t v = 0;
    if (!length) {
        for (int n = 1; n <= 4 && !length; ++n) {
            v = v << 8 | byte(static_cast<size_t>(n) - 1);
            for (const Space& r : spaces_) {
                if (r.length != n) continue;
                bool in = true;   // each byte within its own bounds
                for (int k = 0; k < n && in; ++k) {
                    const uint32_t c = v >> (8 * k) & 255;
                    in = c >= (r.low >> (8 * k) & 255) && c <= (r.high >> (8 * k) & 255);
                }
                if (in) {
                    length = n;
                    break;
                }
            }
        }
        if (!length) {   // no code: as many bytes as the shortest one has
            length = spaces_.empty() ? 2 : 4;
            for (const Space& r : spaces_) length = std::min(length, r.length);
        }
    }
    v = 0;
    for (int n = 0; n < length; ++n) v = v << 8 | byte(static_cast<size_t>(n));
    at = std::min(s.size(), at + static_cast<size_t>(length));
    return v;
}

uint32_t CMap::cid(uint32_t code, int length) const {
    if (identity) return code;
    auto it = std::upper_bound(ranges_.begin(), ranges_.end(), code, [](uint32_t c, const Range& r) { return c < r.low; });
    for (int back = 0; it != ranges_.begin() && back < 8; ++back) {
        --it;
        if (code <= it->high) return it->cid + (code - it->low);
    }
    if (base_) return base_->cid(code, length);
    return unicode != Unicode::No ? code : 0;
}

const std::u32string* CMap::text(uint32_t code) const {
    const auto it = texts_.find(code);
    if (it != texts_.end()) return &it->second;
    return base_ ? base_->text(code) : nullptr;
}

char32_t CMap::charOf(uint32_t code, int length) const {
    if (unicode == Unicode::Utf16) return length == 4 ? 0x10000 + (((code >> 16) - 0xD800) << 10) + ((code & 0xFFFF) - 0xDC00) : code;
    if (unicode == Unicode::Utf8) {
        if (length == 1) return code;
        if (length == 2) return (code >> 8 & 31) << 6 | (code & 63);
        if (length == 3) return (code >> 16 & 15) << 12 | (code >> 8 & 63) << 6 | (code & 63);
        return (code >> 24 & 7) << 18 | (code >> 16 & 63) << 12 | (code >> 8 & 63) << 6 | (code & 63);
    }
    return code;
}

} // namespace bro::pdf::read
