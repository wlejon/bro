#pragma once

// OpenStreetMap's files: .osm.pbf, unpacked on every core and never in memory as
// a whole, and .osm XML.

#include "geo/features.h"
#include "office/archive.h"

#include <functional>
#include <memory>

namespace bro::geo {

/// Some thousand things as the file has them. Tags are pairs of numbers of
/// `strings`; each list of offsets has one more than there are things.
struct OsmBlock {
    std::vector<std::string> strings;

    std::vector<int64_t> nodeIds;
    std::vector<Pt> nodes;
    std::vector<uint32_t> nodeTagAt{0}, nodeTags;

    std::vector<int64_t> wayIds, refs;
    std::vector<uint32_t> refAt{0}, wayTagAt{0}, wayTags;

    struct Member {
        int64_t id;
        uint32_t role;  // of strings
        uint8_t type;   // 0 node, 1 way, 2 relation
    };
    std::vector<int64_t> relationIds;
    std::vector<Member> members;
    std::vector<uint32_t> memberAt{0}, relationTagAt{0}, relationTags;

    /// A tag of a thing, or null.
    const std::string* tag(const std::vector<uint32_t>& at, const std::vector<uint32_t>& tags, size_t i, std::string_view key) const;
};

enum OsmKind : unsigned { kOsmNodes = 1, kOsmWays = 2, kOsmRelations = 4 };

class OsmFile {
public:
    /// Throws when it is neither.
    explicit OsmFile(std::unique_ptr<office::ByteSource> source);

    /// Every block with the kinds asked for. `early` runs on many threads at once
    /// and `each` after it on this one, in the file's order; either may be null.
    void read(unsigned kinds, const std::function<void(OsmBlock&)>& early, const std::function<void(OsmBlock&)>& each) const;

private:
    struct Blob {
        uint64_t at;
        uint32_t bytes;
    };
    std::unique_ptr<office::ByteSource> source_;
    std::vector<Blob> blobs_;
    std::unique_ptr<OsmBlock> whole_;  // of XML
};

/// Places of the nodes asked for, by id.
class OsmPlaces {
public:
    void want(int64_t id) { ids_.push_back(id); }
    void want(std::span<const int64_t> ids) { ids_.insert(ids_.end(), ids.begin(), ids.end()); }
    /// Reads them all; nothing more may be wanted then.
    void fill(const OsmFile& file);
    /// NaN for one the file does not have.
    Pt at(int64_t id) const;
    /// Its number among those wanted, or ~0.
    uint32_t index(int64_t id) const;
    size_t size() const { return ids_.size(); }
    Pt place(uint32_t index) const { return at_[index]; }

private:
    std::vector<int64_t> ids_;
    std::vector<Pt> at_;
};

struct OsmQuery {
    struct Rule {
        std::string key;
        std::vector<std::string> values;  // any when empty
    };
    std::vector<Rule> any;           // a thing with one of these is taken
    std::vector<std::string> tags;   // the tags to keep as columns; all when empty
    bool points = true, lines = true, areas = true;
    Box box;                         // things that meet it; all when empty
};
/// Things as features, with `id` ("n1", "w2", "r3"). Closed ways are areas by the
/// usual keys (building, landuse, natural, ...), and multipolygon relations are
/// put together from their ways.
Layer readOsm(const OsmFile& file, const OsmQuery& query);

}  // namespace bro::geo
