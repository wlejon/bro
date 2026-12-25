// `bro.pdf.pages` (docs/pdf-api.js), over pdf/write/screen_pages.h: a laid out
// element's pages as printing would cut them, kept while it is edited.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_page_options.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/node_handle.h"
#include "dom/text_offsets.h"
#include "engine/engine.h"
#include "pdf/write/screen_pages.h"

#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

namespace writer = pdf::write;

constexpr const char* kPages = "bro.pdf.pages";
constexpr const char* kNoteHeight = "footnoteHeight";

// The elements under a root that a selector is for. Only the blocks right in
// the root that have changed are looked through again.
class Found {
public:
    std::string selector;

    void select(std::string text) {
        selector = std::move(text);
        blocks_.clear();
    }

    std::vector<dom::ElementHandle> in(dom::Element* root) {
        std::vector<dom::ElementHandle> out;
        if (selector.empty()) return out;
        const uint64_t epoch = dom::Element::advancePaintEpoch();
        ++turn_;
        for (dom::Element* child : root->children()) {
            Block& block = blocks_[child];
            if (block.epoch == 0 || child->paintStamp() >= block.epoch) {
                block.epoch = epoch;
                block.elements.clear();
                if (child->matches(selector)) block.elements.emplace_back(child->document(), child);
                for (dom::Element* el : child->querySelectorAll(selector)) block.elements.emplace_back(el->document(), el);
            }
            block.turn = turn_;
            out.insert(out.end(), block.elements.begin(), block.elements.end());
        }
        std::erase_if(blocks_, [this](const auto& b) { return b.second.turn != turn_; });
        return out;
    }

private:
    struct Block {
        uint64_t epoch = 0;
        uint32_t turn = 0;
        std::vector<dom::ElementHandle> elements;
    };
    std::unordered_map<const dom::Element*, Block> blocks_;
    uint32_t turn_ = 0;
};

struct Paged {
    dom::ElementHandle root;
    writer::ScreenPages pages;
    Found gaps, calls;
    std::unordered_map<const dom::Element*, dom::ElementHandle> notes, figures;   // of the last update
    bool busy = false;
};

HostClass g_pages;

Paged& pagedOf(Value self) {
    auto* paged = static_cast<Paged*>(g_pages.unwrap(self));
    if (!paged) ev::throwTypeError(std::string(kPages) + ": not the pages of an element");
    return *paged;
}

// The element, in its document.
dom::Element* rootOf(const Paged& paged) {
    dom::Element* root = paged.root.get();
    if (!root || !root->document() || !hostIsConnected(root)) ev::throwError(std::string(kPages) + ": the element is not in a document");
    return root;
}

bool given(Value v) { return !v.isUndefined() && !v.isNull(); }

std::string selectorOf(Value v, const char* name) {
    if (!given(v)) return {};
    if (!ev::isString(v)) ev::throwTypeError(std::string(kPages) + ": " + name + " is a selector");
    return ev::toUtf8(v);
}

// What is said of the paper, by @page now and by the options.
void readRules(Paged& paged, const dom::Document& doc, Value options) {
    writer::PageDefaults defaults;
    readPageOptions(options, defaults, kPages);
    htmlayout::css::MediaContext media = doc.mediaContext();
    media.mediaType = "print";
    media.colorScheme = "light";
    paged.pages.setRules(writer::PageRules(doc.cascadeSheetSources(), media), defaults);
}

void configure(Paged& paged, Value self, Value options) {
    const ev::Persistent object(self), from(options);
    readRules(paged, *rootOf(paged)->document(), from.get());
    if (!ev::isObject(from.get())) return;
    paged.gaps.select(selectorOf(ev::getProperty(from.get(), "skip"), "skip"));
    paged.calls.select(selectorOf(ev::getProperty(from.get(), "footnotes"), "footnotes"));
    const ev::Persistent height(ev::getProperty(from.get(), kNoteHeight));
    if (given(height.get()) && !ev::isFunction(height.get())) ev::throwTypeError(std::string(kPages) + ": footnoteHeight is a function");
    ev::setProperty(object.get(), kNoteHeight, height.get());
}

// How high each note is, by the element that calls it. The function asked may
// change the document.
std::vector<std::pair<dom::ElementHandle, float>> noteHeights(Paged& paged, Value self) {
    std::vector<std::pair<dom::ElementHandle, float>> out;
    const std::vector<dom::ElementHandle> calls = paged.calls.in(rootOf(paged));
    if (calls.empty()) return out;
    const ev::Persistent object(self), height(ev::getProperty(object.get(), kNoteHeight));
    if (!ev::isFunction(height.get())) ev::throwTypeError(std::string(kPages) + ": footnotes need footnoteHeight");
    for (const dom::ElementHandle& call : calls) {
        dom::Element* el = call.get();
        if (!el) continue;
        const Value arg = hostElementValue(el);
        const ev::CallResult r = ev::call(height.get(), object.get(), std::span<const Value>(&arg, 1));
        if (r.thrown) ev::throwValue(r.value);
        const double px = r.value.isNumber() ? r.value.asNumber() : NAN;
        if (!std::isfinite(px) || px < 0 || px > 1e6) ev::throwTypeError(std::string(kPages) + ": footnoteHeight gives a height in px");
        out.emplace_back(call, static_cast<float>(px));
    }
    return out;
}

Value updateFn(Value self, std::span<const Value> args) {
    Paged& paged = pagedOf(self);
    if (paged.busy) ev::throwError(std::string(kPages) + ": footnoteHeight cannot update the pages it is asked for");
    struct Busy {
        bool& flag;
        explicit Busy(bool& f) : flag(f) { flag = true; }
        ~Busy() { flag = false; }
    } const busy(paged.busy);
    const ev::Persistent object(self);
    if (const Value options = argAt(args, 0); ev::isObject(options)) configure(paged, object.get(), options);

    const auto heights = noteHeights(paged, object.get());
    dom::Element* root = rootOf(paged);
    writer::ScreenPages::Elements gaps;
    for (const dom::ElementHandle& gap : paged.gaps.in(root))
        if (const dom::Element* el = gap.get()) gaps.insert(el);
    writer::ScreenPages::Notes notes;
    paged.notes.clear();
    for (const auto& [call, height] : heights)
        if (const dom::Element* el = call.get()) {
            notes.emplace(el, height);
            paged.notes.emplace(el, call);
        }
    if (engine::Engine* engine = hostEngine()) engine->flushLayoutForRead(root->document());

    const writer::ScreenPages::Change change = paged.pages.update(root, std::move(gaps), std::move(notes));
    paged.figures.clear();
    for (const writer::Flow::Float& f : paged.pages.flow().floats) {
        auto* el = const_cast<dom::Element*>(f.element);
        paged.figures.emplace(f.element, dom::ElementHandle(el->document(), el));
    }
    ObjectBuilder out;
    out.set("from", static_cast<uint32_t>(change.from));
    out.set("to", static_cast<uint32_t>(change.to));
    out.set("moved", static_cast<double>(change.moved));
    return out.get();
}

Value pageFn(Value self, std::span<const Value> args) {
    const Paged& paged = pagedOf(self);
    const double at = numAt(args, 0);
    const std::vector<writer::Sheet>& sheets = paged.pages.sheets();
    if (!(at >= 0 && at < static_cast<double>(sheets.size()))) return ev::undefined();
    const size_t i = static_cast<size_t>(at);
    const writer::Sheet& sheet = sheets[i];
    const writer::PageStyle& style = sheet.style;

    ObjectBuilder out;
    out.set("number", sheet.number);
    out.set("counter", sheet.counter);
    out.set("name", sheet.kind.name);
    out.set("first", sheet.kind.first);
    out.set("left", sheet.kind.left);
    out.set("blank", sheet.kind.blank);
    out.set("width", static_cast<double>(style.width));
    out.set("height", static_cast<double>(style.height));
    ObjectBuilder margins;
    margins.set("top", static_cast<double>(style.top));
    margins.set("right", static_cast<double>(style.right));
    margins.set("bottom", static_cast<double>(style.bottom));
    margins.set("left", static_cast<double>(style.left));
    out.set("margins", margins.get());

    float head = 0, foot = 0, scale = 1;
    bool past = false;
    ArrayBuilder figures;
    for (const writer::Piece& piece : sheet.pieces) {
        if (piece.figure) {
            const auto known = paged.figures.find(piece.figure);
            dom::Element* el = known == paged.figures.end() ? nullptr : known->second.get();
            if (!el) continue;
            ObjectBuilder f;
            f.set("element", hostElementValue(el));
            f.set("y", static_cast<double>(piece.at));
            f.set("scale", static_cast<double>(piece.scale));
            figures.push(f.get());
        } else if (piece.repeated) (past ? foot : head) += piece.to - piece.from;
        else past = true, scale = piece.scale;
    }
    const bool blank = sheet.kind.blank;
    out.set("y", blank ? 0.0 : static_cast<double>(paged.pages.flow().onScreen(sheet.from)));
    out.set("head", static_cast<double>(head));
    out.set("foot", static_cast<double>(foot));
    out.set("above", static_cast<double>(sheet.above));
    out.set("filled", blank ? 0.0 : static_cast<double>(sheet.above + head + sheet.to - sheet.from));
    out.set("figures", figures.get());
    out.set("scale", static_cast<double>(scale));

    const std::optional<writer::ScreenPages::Place> start = paged.pages.beginning(i);
    if (start) {
        ObjectBuilder place;
        place.set("node", hostNodeValue(const_cast<dom::Node*>(start->node)));
        place.set("offset", dom::nodeOffsetToUtf16(start->node, start->offset));
        out.set("start", place.get());
    } else {
        out.setNull("start");
    }

    ArrayBuilder notes;
    for (const writer::Sheet::Note& note : sheet.notes) {
        const auto known = paged.notes.find(note.element);
        dom::Element* call = known == paged.notes.end() ? nullptr : known->second.get();
        if (!call) continue;
        ObjectBuilder n;
        n.set("call", hostElementValue(call));
        n.set("y", static_cast<double>(note.at));
        n.set("scale", static_cast<double>(note.scale));
        notes.push(n.get());
    }
    out.set("notes", notes.get());
    if (sheet.notes.empty()) out.setNull("notesTop");
    else out.set("notesTop", static_cast<double>(sheet.notesAt));
    return out.get();
}

Value pageOfFn(Value self, std::span<const Value> args) {
    const Paged& paged = pagedOf(self);
    const dom::Element* root = rootOf(paged);
    const dom::Node* node = hostNodeOf(argAt(args, 0));
    if (!node) ev::throwTypeError(std::string(kPages) + ": pageOf needs a node");
    if (engine::Engine* engine = hostEngine()) engine->flushLayoutForRead(root->document());
    const auto sheet = paged.pages.sheetOf(root, {node, dom::nodeOffsetToBytes(node, i32At(args, 1))});
    return ev::fromDouble(sheet ? static_cast<double>(*sheet) : -1.0);
}

Value pagesFn(Value, std::span<const Value> args) {
    dom::Element* root = hostElementOf(argAt(args, 0));
    if (!root) ev::throwTypeError(std::string(kPages) + ": an element is needed");
    const ev::Persistent options(argAt(args, 1));
    auto made = std::make_unique<Paged>();
    Paged& paged = *made;
    paged.root.assign(root->document(), root);
    const ev::Persistent object(g_pages.createInstance(std::move(made)));
    configure(paged, object.get(), options.get());
    updateFn(object.get(), {});
    return object.get();
}

}  // namespace

void installPdfPagesApi(Value broRoot) {
    const ev::Persistent bro(broRoot);
    g_pages.install(
        "PdfPages", 0, [](Value, std::span<const Value>) -> Value { return ev::throwTypeError("PdfPages: use bro.pdf.pages"); },
        [](ObjectBuilder& b) {
            b.def("update", 1, updateFn);
            b.def("page", 1, pageFn);
            b.def("pageOf", 2, pageOfFn);
            b.accessor("count", [](Value self, std::span<const Value>) -> Value {
                return ev::fromDouble(static_cast<double>(pagedOf(self).pages.sheets().size()));
            });
        },
        /*global=*/false);
    const Value there = ev::getProperty(bro.get(), "pdf");
    const bool made = !ev::isObject(there);
    ObjectBuilder pdf(made ? ev::createObject() : there);
    pdf.def("pages", 2, pagesFn);
    if (made) ev::setProperty(bro.get(), "pdf", pdf.get());
}

}  // namespace bro::bronze_host
