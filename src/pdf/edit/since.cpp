// What an addition to a file changed in the document: objects written again are
// compared with what they were, and led back to the pages, annotations and
// fields that use them.

#include "pdf/edit/save.h"
#include "pdf/edit/signatures.h"

#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <unordered_set>

namespace bro::pdf::edit {

namespace {

constexpr size_t kMost = 10'000;

std::string written(const Object& o) {
    std::string out;
    if (const read::StreamBody* const b = o.stream()) {
        append(out, Object::ofDict(o.dict()));
        out.append(reinterpret_cast<const char*>(b->data), b->size);
    } else {
        append(out, o);
    }
    return out;
}

class Comparison {
public:
    Comparison(Document& before, Document& now, size_t end) : a_(before), b_(now) {
        for (const int num : b_.writtenSince(end)) {
            if (b_.budget.spent()) break;
            if (written(a_.load({num, 0})) != written(b_.load({num, 0}))) other_.insert(num);
        }
    }

    std::vector<Change> run() {
        if (other_.empty()) return {};
        std::unordered_map<int, int> was;
        const std::vector<Page>&old = a_.pages(), &all = b_.pages();
        for (size_t i = 0; i < old.size(); ++i) was.emplace(old[i].ref.num, static_cast<int>(i));
        for (size_t i = 0; i < all.size() && !full(); ++i) {
            const int at = static_cast<int>(i);
            const auto it = was.find(all[i].ref.num);
            if (it == was.end()) {
                add("page", "added", at, "");
                continue;
            }
            const Page& p = old[static_cast<size_t>(it->second)];
            was.erase(it);
            if (looksOther(p, all[i])) add("page", "changed", at, "");
            annotations(p, all[i], at);
        }
        std::vector<int> gone;
        for (const auto& [num, i] : was) gone.push_back(i);
        std::sort(gone.begin(), gone.end());
        for (const int i : gone) add("page", "removed", i, "");
        catalog();
        return std::move(out_);
    }

private:
    bool full() { return out_.size() >= kMost || b_.budget.spent(); }
    void add(const char* what, const char* how, int page, std::string name) {
        if (out_.size() < kMost) out_.push_back({what, how, page, std::move(name)});
    }

    /// Whether an object that is other now is among what `o` is drawn with.
    bool leads(const Object& o, int depth = 0) {
        if (depth > 100) return false;
        if (o.isRef()) {
            const int num = o.ref().num;
            if (other_.count(num)) return true;
            if (const auto it = known_.find(num); it != known_.end()) return it->second;
            known_[num] = false;   // while it is looked at
            const Object there = b_.load(o.ref());
            if (there.dict()["Type"].isName("Page") || b_.budget.spent()) return false;
            return known_[num] = leads(there, depth + 1);
        }
        for (const Object& i : o.items()) if (leads(i, depth + 1)) return true;
        for (const auto& [key, v] : o.dict().entries())
            if (key != "Parent" && key != "P" && key != "Pg" && key != "Popup" && key != "Dest" && key != "IRT" && leads(v, depth + 1)) return true;
        return false;
    }
    bool isOther(const Object& from, const Object& to) { return written(from) != written(to) || leads(to); }

    bool looksOther(const Page& p, const Page& q) {
        if (p.rotate != q.rotate || p.unit != q.unit || p.box.left != q.box.left || p.box.top != q.box.top || p.box.right != q.box.right || p.box.bottom != q.box.bottom) return true;
        return isOther(p.dict.dict()["Contents"], q.dict.dict()["Contents"]) || isOther(inherited(a_, p.dict, "Resources"), inherited(b_, q.dict, "Resources"));
    }

    static std::string keyOf(const Object& raw) { return raw.isRef() ? std::to_string(raw.ref().num) : written(raw); }

    std::string fieldName(Document& doc, const Object& widget) {
        std::string name;
        Object o = widget;
        for (int i = 0; i < 32 && o.isDict(); ++i, o = doc.at(o, "Parent"))
            if (o.dict().has("T")) name = read::textString(doc.at(o, "T").text()) + (name.empty() ? "" : ".") + name;
        return name;
    }

    void tell(Document& doc, const Object& a, const char* how, int page) {
        const std::string kind = doc.at(a, "Subtype").text();
        if (kind == "Popup") return;
        if (kind != "Widget") {
            std::string name = kind;
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return add("annotation", how, page, std::move(name));
        }
        const bool sign = doc.resolve(inherited(doc, a, "FT")).isName("Sig");
        fields_ = true;
        add(sign ? "signature" : "field", how, page, fieldName(doc, a));
    }

    void annotations(const Page& p, const Page& q, int page) {
        const Object before = a_.at(p.dict, "Annots"), now = b_.at(q.dict, "Annots");
        std::unordered_map<std::string, Object> was;
        for (const Object& raw : before.items()) was.emplace(keyOf(raw), raw);
        for (const Object& raw : now.items()) {
            if (full()) return;
            const Object a = b_.resolve(raw);
            const auto it = was.find(keyOf(raw));
            if (it == was.end()) {
                tell(b_, a, "added", page);
                continue;
            }
            const Object old = a_.resolve(it->second);
            was.erase(it);
            const Object value = a_.resolve(inherited(a_, old, "V"));
            const bool filled = isOther(inherited(a_, old, "V"), inherited(b_, a, "V"));
            if (filled && value.isNull() && b_.resolve(inherited(b_, a, "FT")).isName("Sig")) tell(b_, a, "added", page);
            else if (filled || leads(raw)) tell(b_, a, "changed", page);
        }
        for (const auto& [key, raw] : was) tell(a_, a_.resolve(raw), "removed", page);
    }

    /// What is of no page: scripts, names, bookmarks, files.
    void catalog() {
        const Dict &from = a_.catalog().dict(), &to = b_.catalog().dict();
        std::vector<std::string> keys;
        for (const Dict* d : {&from, &to}) for (const auto& [key, v] : d->entries()) keys.push_back(key);
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
        for (const std::string& key : keys) {
            if (full()) return;
            // The pages were compared, and the rest is about the file or its signatures.
            if (key == "Pages" || key == "Type" || key == "Version" || key == "Extensions" || key == "Metadata" || key == "Perms" || key == "DSS") continue;
            if (key == "AcroForm" && fields_) continue;
            if (isOther(from[key], to[key])) add("document", !from.has(key) ? "added" : !to.has(key) ? "removed" : "changed", -1, key);
        }
    }

    Document &a_, &b_;
    std::unordered_set<int> other_;         // objects that say something else now
    std::unordered_map<int, bool> known_;   // whether an object leads to one
    std::vector<Change> out_;
    bool fields_ = false;
};

} // namespace

std::vector<Change> changesSince(Document& doc, size_t end) {
    const std::unique_ptr<Document> before = doc.before(end), now = doc.before(doc.file().size());
    if (!before || !now) return {};
    return Comparison(*before, *now, end).run();
}

} // namespace bro::pdf::edit
