#pragma once

// A PDF file opened: its cross-references (rebuilt when they are damaged), its
// objects as they are asked for, its streams decoded and its pages.
//
// The file is not trusted. Whatever is asked for comes back as something; what
// was wrong is told in problems(). A Document is used by one thread at a time.

#include "gfx/paint.h"
#include "pdf/read/crypt.h"
#include "pdf/read/filters.h"
#include "pdf/read/object.h"

#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::pdf::read {

class ColorSpace;
class Font;
class IccProfile;

struct Page {
    Object dict;
    Ref ref;
    gfx::Rect box;          // what is shown (the crop box within the media box), in the page's own units
    int rotate = 0;         // 0, 90, 180 or 270, clockwise
    float unit = 1;         // points to one of the page's units
    Object resources;

    /// Upright, in points.
    float width() const { return (rotate % 180 ? box.height() : box.width()) * unit; }
    float height() const { return (rotate % 180 ? box.width() : box.height()) * unit; }
    /// From the page's own space (y up) to points from the upright top left.
    gfx::Matrix toTopLeft() const;
};

struct Decoded {
    Bytes bytes;
    std::string image;   // "DCTDecode" or "JPXDecode": `bytes` are such a file
};

class Document {
public:
    /// Null with `why`, and `locked` when it is only the password that is wrong.
    static std::unique_ptr<Document> open(std::shared_ptr<const Bytes> file, const std::string& password, std::string& why, bool& locked);
    /// Of bytes that `keep` holds.
    static std::unique_ptr<Document> open(std::shared_ptr<const void> keep, std::span<const uint8_t> file, const std::string& password, std::string& why, bool& locked);
    /// The document that the first `end` bytes of its file are, which it was
    /// before it was added to; null when they are none.
    std::unique_ptr<Document> before(size_t end) const;
    ~Document();

    Object load(Ref r);
    /// What a reference leads to, or the object itself.
    Object resolve(const Object& o);
    Object at(const Dict& from, std::string_view key) { return resolve(from[key]); }
    Object at(const Object& from, std::string_view key) { return resolve(from.dict()[key]); }
    /// Every item resolved.
    std::vector<Object> list(const Object& array);
    std::vector<double> numbers(const Object& array);
    /// With all the references in it followed, some levels deep.
    Object whole(const Object& o, int depth = 6);

    /// A stream through its filters, up to one that makes a picture.
    Decoded decode(const Object& stream);
    Bytes bytes(const Object& stream) { return decode(stream).bytes; }

    const Dict& trailer() const { return trailer_; }
    const Object& catalog() const { return catalog_; }
    const std::string& version() const { return version_; }
    const Crypt* crypt() const { return crypt_.get(); }
    bool repaired() const { return repaired_; }

    const std::vector<Page>& pages();
    /// The number of the page that is this object, or -1.
    int pageOf(Ref r);

    void problem(const std::string& what);
    const std::vector<std::string>& problems() const { return problems_; }

    // Changes: every reading above sees them at once, and pdf/edit writes them
    // to a file. Lists of pages handed out before one are no longer good.

    /// A number that no object has.
    int fresh();
    void put(int num, Object o);
    int add(Object o) {
        const int num = fresh();
        put(num, std::move(o));
        return num;
    }
    const std::unordered_map<int, Object>& changes() const { return changes_; }
    void putTrailer(const std::string& key, Object o);

    /// All the changes until now, to go back or forth to.
    struct State {
        std::unordered_map<int, Object> changes;
        Dict trailer;
        Object catalog;
    };
    State state() const { return {changes_, trailer_, catalog_}; }
    void rewind(const State& s) {
        changes_ = s.changes;
        trailer_ = s.trailer;
        catalog_ = s.catalog;
        forget();
    }

    /// A stream's bytes as its filters read them: decrypted, but not decoded.
    Bytes stored(const Object& stream);
    std::span<const uint8_t> file() const { return file_; }
    /// The objects of the file that were written behind `end`.
    std::vector<int> writtenSince(size_t end) const;
    /// Where the file's cross-references begin, as it says itself, and whether they are a stream.
    size_t xrefAt() const { return xrefAt_; }
    bool xrefIsStream() const { return xrefIsStream_; }
    int generation(int num) const {
        const auto it = entries_.find(num);
        return it != entries_.end() && it->second.kind == Entry::Plain ? it->second.gen : 0;
    }

    Budget budget;

    // Kept from page to page, by object number.
    std::unordered_map<int, std::shared_ptr<Font>> fonts;
    std::unordered_map<int, gfx::ImageRef> images;
    size_t imageBytes = 0;
    std::unordered_map<int, std::shared_ptr<const IccProfile>> profiles;
    std::shared_ptr<const ColorSpace> inks;   // what its CMYK is, from the press it is made for; null until it is asked

private:
    void forget() {
        fonts.clear();
        images.clear();
        imageBytes = 0;
        profiles.clear();
        inks = nullptr;
        walked_ = false;
    }
    struct Entry {
        enum : uint8_t { Free, Plain, Packed } kind = Free;
        int gen = 0;         // Packed: its place in the stream
        uint64_t at = 0;     // Packed: the stream's number
    };
    struct Pack {   // an object stream
        int num = 0;
        std::shared_ptr<const Bytes> bytes;
        std::vector<std::pair<int, size_t>> objects;
    };

    Document(std::shared_ptr<const void> keep, std::span<const uint8_t> file);
    static std::unique_ptr<Document> begin(std::unique_ptr<Document> d, const std::string& password, std::string& why, bool& locked);
    bool readXrefs();
    bool readSection(size_t at, Dict& first, bool haveFirst, std::vector<size_t>& next);
    bool readTable(Parser& in);
    bool readXrefStream(const Object& stream);
    void enter(int num, const Entry& e);
    void repair();
    bool unlock(const std::string& password, std::string& why, bool& locked);
    /// The object that begins at `at`; `num` and `gen` get what it says it is.
    bool readAt(size_t at, Ref& id, Object& out, bool sealed);
    Object readStream(size_t at, Object dict, Ref id, bool sealed);
    Object unsealed(const Object& o, Ref id, int depth);
    std::shared_ptr<const Pack> pack(int num);
    void walk(const Object& node, Ref ref, Page inherited, int depth, std::unordered_set<int>& seen);

    std::shared_ptr<const void> keep_;   // what `file_` lies in
    std::span<const uint8_t> file_;
    const uint8_t* data_;
    size_t size_;
    size_t base_ = 0;   // where "%PDF-" is: offsets count from there
    std::unordered_map<int, Entry> entries_;
    std::unordered_map<int, Object> objects_;
    std::unordered_set<int> loading_;
    std::vector<std::shared_ptr<const Pack>> packs_;
    Dict trailer_;
    Object catalog_;
    std::string version_;
    std::shared_ptr<const Crypt> crypt_, shared_;   // the latter of the document this is an earlier state of
    int cryptNum_ = 0;
    bool repaired_ = false;
    bool walked_ = false;
    std::vector<Page> pages_;
    std::unordered_map<int, int> pageNumbers_;
    std::vector<std::string> problems_;
    std::unordered_map<int, Object> changes_;
    int next_ = 0;      // for fresh()
    size_t xrefAt_ = 0;
    bool xrefIsStream_ = false;
};

} // namespace bro::pdf::read
