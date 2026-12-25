#pragma once

// Tagged PDF: what each part of the drawing is of, and from that the document's
// structure, in the order it is read whatever order it was painted in. A
// subject is a text node, an element that is a picture of its own, or a part an
// element has made for it (::before, ::after, a footnote's call, a list's marker).

#include "pdf/write/doc.h"

#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::dom { class Document; class Element; class Node; }

namespace bro::pdf::write {

/// Marked content: its number in its page's streams, and its subject.
struct Mark {
    int id = 0, subject = 0;
};

class Tags {
public:
    using FrameDocument = std::function<dom::Document*(dom::Element*)>;

    /// The number of a subject; 0 for one that is only decoration (aria-hidden,
    /// alt=""). `part` is a pseudo-element's name, "marker", or nothing.
    int subject(const dom::Node* node, std::string_view part);
    /// Whether it is an element drawn whole.
    bool isWhole(int subject) const { return subject > 0 && subjects_[size_t(subject) - 1].element; }

    /// A key of the parent tree: a stream's /StructParents.
    int newKey() { return nextKey_++; }
    /// The marks of the stream with that key, on `sheet`; `form` is the stream's
    /// object, or 0 for the page's own.
    void keep(int key, size_t sheet, int form, const std::vector<Mark>& marks);
    /// The key of a link's annotation: of the element `el`, or of the call of
    /// the footnote `el`; or, with `field`, of the form field that `el` is.
    int annotation(const dom::Element* el, bool call, int object, size_t sheet, bool field = false);

    /// Writes the structure of what is in `root`; the tree's object.
    int write(Doc& doc, const dom::Element* root, const std::vector<int>& pages, const FrameDocument& frameDocument);
    /// Whether the structure written is as PDF/UA-1 wants one: figures have
    /// their text, headings skip no level, tables and lists are whole.
    bool accessible() const;

private:
    struct Item {
        size_t sheet = 0;
        int form = 0, mark = 0;
    };
    struct Subject {
        const dom::Element* element = nullptr;   // drawn whole
        std::vector<Item> items;
        int node = -1;                           // what it is in
    };
    struct Annotation {
        int key = 0, object = 0;
        size_t sheet = 0;
        bool field = false;
        bool placed = false;
    };
    struct Kid {                                 // a node, or a subject
        int node = -1, subject = 0;
    };
    struct Node {
        std::string type, more;                  // `more`: of its dictionary
        std::string id;
        const dom::Element* block = nullptr;     // whose loose text a paragraph was made for
        int parent = -1, object = 0;
        std::vector<Kid> kids;
        std::vector<size_t> annotations;
        bool shown = false;
    };
    struct Stream {
        int key = 0;
        std::vector<Mark> marks;
    };

    int add(int parent, std::string type, std::string more = {});
    /// Where text and links in `at` go: a paragraph, where it holds none itself.
    int lineIn(int at, const dom::Element* block);
    void put(int at, const dom::Element* block, const dom::Node* node, char part);
    void putWhole(int at, const dom::Element* block, const dom::Element* el, std::string more);
    void putAnnotations(int at, const dom::Element* el, bool call);
    void walk(const dom::Element* el, int at, const dom::Element* block, const FrameDocument& frameDocument);
    /// What the walk did not come by, at the end.
    void putRest();
    bool settle(int node);

    std::map<std::pair<const dom::Node*, char>, int> known_;
    std::vector<Subject> subjects_;              // number n is at n - 1
    std::vector<Annotation> annotations_;
    std::map<std::pair<const dom::Element*, bool>, std::vector<size_t>> annotationsOf_;
    std::vector<Stream> streams_;
    std::vector<Node> nodes_;
    int nextKey_ = 0;
};

} // namespace bro::pdf::write
