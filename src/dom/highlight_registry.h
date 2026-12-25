#pragma once

// The CSS Custom Highlight API's engine half (css-highlight-api-1). A
// Highlight is a set of ranges with a priority and a type; a document's
// HighlightRegistry names highlights (CSS.highlights), and the painter asks it
// which stretches of a text node each named highlight covers
// (layout/highlight_paint.cpp styles them by ::highlight(name)).
//
// Main thread only, like the DOM.

#include "dom/node_handle.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::dom {

class Document;
class Node;
class Range;
class TextNode;

enum class HighlightType : uint8_t { Highlight, SpellingError, GrammarError };

class Highlight {
public:
    HighlightType type() const { return type_; }
    int priority() const { return priority_; }
    void setType(HighlightType t);
    void setPriority(int p);

    // Each range added answers the key it is removed by. A live Range is
    // followed as it moves; a static one keeps its boundary points (offsets in
    // UTF-16 units, as a script gave them) whatever the tree does.
    uint32_t addLive(std::shared_ptr<Range> range);
    uint32_t addStatic(Node* start, int startOffset, Node* end, int endOffset);
    void remove(uint32_t key);
    void clear();

private:
    friend class HighlightRegistry;
    struct Entry {
        std::shared_ptr<Range> live;
        NodeHandle<Node> start, end;
        int startOffset = 0, endOffset = 0;
    };
    void changed();

    HighlightType type_ = HighlightType::Highlight;
    int priority_ = 0;
    uint32_t nextKey_ = 1;
    std::map<uint32_t, Entry> entries_;
};

class HighlightRegistry {
public:
    // One registered highlight as the painter needs it. Layers are in painting
    // order: lowest priority first, and among equals the first registered.
    struct Layer {
        std::string name;
        HighlightType type = HighlightType::Highlight;
        bool operator==(const Layer&) const = default;
    };
    // A stretch of a text node's data, in bytes, that a layer covers.
    struct Span {
        int start = 0, end = 0;
        uint32_t layer = 0;
        bool operator==(const Span&) const = default;
    };

    explicit HighlightRegistry(Document* doc);
    ~HighlightRegistry();
    HighlightRegistry(const HighlightRegistry&) = delete;
    HighlightRegistry& operator=(const HighlightRegistry&) = delete;

    // The document's registry, made on first ask; `find` answers null while a
    // document has none.
    static HighlightRegistry& of(Document* doc);
    static HighlightRegistry* find(Document* doc);

    void set(const std::string& name, std::shared_ptr<Highlight> highlight);
    void erase(const std::string& name);
    void clear();

    // Works the spans out again if a highlight, a range or the document
    // changed, and marks the elements whose highlighted text differs as
    // painting something new. The draw pass calls it before it starts.
    static void refresh(Document* doc);

    // The spans covering `text` as of the last refresh, in layer order, or
    // null. Layers index layers().
    const std::vector<Span>* spansOf(const TextNode* text) const;
    const std::vector<Layer>& layers() const { return layers_; }

    // A live range moved without the tree changing (Range.setStart, ...).
    static void noteRangeMoved(const Range* range);

private:
    friend class Highlight;
    struct Named {
        std::string name;
        std::shared_ptr<Highlight> highlight;
        uint64_t order = 0;
    };
    struct Covered {
        uint32_t nodeId = 0;
        std::vector<Span> spans;
    };
    using Index = std::unordered_map<const TextNode*, Covered>;

    void touch();
    bool contains(const Highlight* h) const;
    void rebuild();

    Document* doc_;
    std::vector<Named> named_;
    uint64_t nextOrder_ = 0;
    bool stale_ = false;
    uint64_t builtEpoch_ = 0;
    uint64_t builtSheets_ = 0;
    std::vector<Layer> layers_;
    Index index_;
};

} // namespace bro::dom
