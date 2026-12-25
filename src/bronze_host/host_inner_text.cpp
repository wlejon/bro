// HTMLElement.innerText and outerText (HTML §3.2.7): the text as rendered.
// The getter is the "rendered text collection steps" over computed style:
// white space collapsed as CSS collapses it, a newline for each <br>, a line
// break (two for a <p>) around each block, tabs between cells. An element
// that is not rendered answers its textContent.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_inner_text.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"

#include "dom/document.h"
#include "dom/document_fragment.h"
#include "dom/element.h"
#include "dom/insertion.h"
#include "dom/text_node.h"
#include "engine/engine.h"
#include "layout/text_case.h"
#include "util/string_utils.h"

#include <algorithm>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace bro::bronze_host {

namespace {

bool among(std::string_view s, std::initializer_list<std::string_view> set) {
    return std::find(set.begin(), set.end(), s) != set.end();
}

std::string_view styleOf(const dom::Element* el, const char* name) {
    const auto& cs = el->computedStyle();
    const auto it = cs.find(name);
    return it == cs.end() ? std::string_view() : std::string_view(it->second);
}

const dom::Element* asElement(const dom::Node* n) {
    return n && n->nodeType() == dom::NodeType::Element ? static_cast<const dom::Element*>(n) : nullptr;
}

std::string tagOf(const dom::Element* el) { return util::toLower(el->tagName()); }

// Elements whose children are never laid out: replaced content, and the
// parts of an SVG that only define things.
bool hidesChildren(const dom::Element* el, const std::string& tag) {
    if (el->ns() == dom::Element::Namespace::HTML)
        return among(tag, {"input", "textarea", "iframe", "audio", "video", "canvas", "object", "img", "embed", "br",
                           "appview", "terminal", "remoteview", "template", "noscript", "progress", "meter"});
    if (el->ns() == dom::Element::Namespace::SVG)
        return among(tag, {"defs", "clippath", "mask", "pattern", "marker", "symbol", "lineargradient",
                           "radialgradient", "stop", "title", "desc", "metadata", "style", "script", "filter"});
    return false;
}

// A text node in an SVG is drawn only inside a <text> (or a foreignObject,
// whose content is HTML).
bool svgDrawsText(const dom::Element* el) {
    for (; el && el->ns() == dom::Element::Namespace::SVG; el = el->parentElement())
        if (tagOf(el) == "text") return true;
    return false;
}

// The part of a closed <details> its summary does not show.
bool inClosedDetails(const dom::Node* child, const dom::Element* parent) {
    if (tagOf(parent) != "details" || parent->hasAttribute("open")) return false;
    for (const dom::Element* el : parent->children())
        if (tagOf(el) == "summary") return child != el;
    return true;
}

bool isRendered(const dom::Element* el) {
    if (!hostIsConnected(const_cast<dom::Element*>(el))) return false;
    if (styleOf(el, "display") == "none") return false;
    if (el->ns() == dom::Element::Namespace::SVG && hidesChildren(el, tagOf(el))) return false;
    const dom::Node* child = el;
    for (const dom::Element* p = el->parentElement(); p; child = p, p = p->parentElement()) {
        if (styleOf(p, "display") == "none" || inClosedDetails(child, p)) return false;
        const std::string tag = tagOf(p);
        if (hidesChildren(p, tag)) return false;
    }
    return true;
}

class Collector {
public:
    void children(const dom::Element* el) {
        const std::string tag = tagOf(el);
        if (hidesChildren(el, tag)) return;
        const bool select = tag == "select" && el->ns() == dom::Element::Namespace::HTML;
        for (const dom::Node* child : el->childNodes()) {
            if (inClosedDetails(child, el)) continue;
            if (const dom::Element* kid = asElement(child)) {
                element(kid, el);
            } else if (child->nodeType() == dom::NodeType::Text && !select && tag != "optgroup") {
                text(static_cast<const dom::TextNode*>(child)->data(), el);
            }
        }
    }

    std::string take() {
        space_ = false;
        return std::move(out_);
    }

private:
    void element(const dom::Element* el, const dom::Element* parent) {
        std::string_view display = styleOf(el, "display");
        const std::string tag = tagOf(el);
        const bool html = el->ns() == dom::Element::Namespace::HTML;
        const bool choice = html && (tag == "option" || tag == "optgroup");
        if (!choice && (display == "none" || styleOf(el, "-x-flow-collapse") == "collapse")) return;
        if (display == "contents") {
            children(el);
            return;
        }
        const bool visible = styleOf(el, "visibility").empty() || styleOf(el, "visibility") == "visible";
        if (html && tag == "br") {
            if (visible) newline();
            return;
        }
        const std::string_view floated = styleOf(el, "float");
        const std::string_view position = styleOf(el, "position");
        const std::string_view around = styleOf(parent, "display");
        const bool outOfFlow = (!floated.empty() && floated != "none") || position == "absolute" || position == "fixed";
        const bool item = among(around, {"flex", "inline-flex", "grid", "inline-grid"});
        // A formula is one line, whatever is in it.
        const bool inFormula = el->ns() == dom::Element::Namespace::MathML &&
                               parent->ns() == dom::Element::Namespace::MathML && display.ends_with("math");
        const bool inlineLevel = inFormula || display.empty() || display == "math" || display == "inline math" || display == "inline" || display.substr(0, 7) == "inline-" ||
                                 display == "ruby" || display == "ruby-text" || display == "ruby-base";
        const bool cell = display == "table-cell", row = display == "table-row";
        const bool tablePart = cell || row ||
                               among(display, {"table-row-group", "table-header-group", "table-footer-group",
                                               "table-column", "table-column-group"});
        const bool block = choice || outOfFlow || item || (!inlineLevel && !tablePart);
        const bool atomic = !block && display.substr(0, 7) == "inline-";
        const bool replaced = !block && html && hidesChildren(el, tag);
        const int breaks = !visible ? 0 : html && tag == "p" ? 2 : block ? 1 : 0;

        if (atomic || replaced || (html && !block && among(tag, {"button", "select"}))) {
            // Its own formatting context: the space before it stays.
            flushSpace();
            lineStart_ = true;
            children(el);
            space_ = false;
            lineStart_ = false;
            if (breaks) require(breaks);
            return;
        }
        if (block || tablePart) lineEnd();
        if (breaks) require(breaks);
        children(el);
        if (block || tablePart) lineEnd();
        if (breaks) require(breaks);
        if (visible && cell && nextOf(el, "table-cell")) emit("\t");
        if (visible && row && laterRow(el)) emit("\n");
        if (cell || row) lineStart_ = true;
    }

    static bool nextOf(const dom::Element* el, std::string_view display) {
        const dom::Element* parent = el->parentElement();
        if (!parent) return false;
        bool after = false;
        for (const dom::Element* kid : parent->children()) {
            if (after && styleOf(kid, "display") == display) return true;
            if (kid == el) after = true;
        }
        return false;
    }

    // Whether another row of the same table follows, in its group or a later
    // one.
    static bool laterRow(const dom::Element* row) {
        if (nextOf(row, "table-row")) return true;
        const dom::Element* group = row->parentElement();
        if (!group || !among(styleOf(group, "display"), {"table-row-group", "table-header-group", "table-footer-group"}))
            return false;
        const dom::Element* table = group->parentElement();
        bool after = false;
        for (const dom::Element* kid : table ? table->children() : group->children()) {
            if (after) {
                if (styleOf(kid, "display") == "table-row") return true;
                for (const dom::Element* r : kid->children())
                    if (styleOf(r, "display") == "table-row") return true;
            }
            if (kid == group) after = true;
        }
        return false;
    }

    void text(const std::string& data, const dom::Element* parent) {
        if (parent->ns() == dom::Element::Namespace::SVG && !svgDrawsText(parent)) return;
        const std::string_view visibility = styleOf(parent, "visibility");
        if (!visibility.empty() && visibility != "visible") return;
        const std::string_view display = styleOf(parent, "display");
        // White space between the parts of a table has no box.
        if (among(display, {"table", "inline-table", "table-row", "table-row-group", "table-header-group",
                            "table-footer-group", "table-column-group"}) &&
            std::all_of(data.begin(), data.end(), isSpace))
            return;
        const std::string_view ws = styleOf(parent, "white-space");
        const bool preserve = ws.substr(0, 8) == "pre-wrap" || ws == "pre" || ws == "break-spaces" ||
                              ws.substr(0, 8) == "preserve" || ws == "pre nowrap";
        const std::string shown = transformed(data, parent, preserve);
        const bool keepLines = preserve || ws == "pre-line" || ws.substr(0, 15) == "preserve-breaks";
        std::string run;
        const auto flushRun = [&] {
            if (run.empty()) return;
            flushSpace();
            emit(run);
            lineStart_ = false;
            run.clear();
        };
        const bool collapse = !preserve || ws.substr(0, 15) == "preserve-breaks";
        for (char c : shown) {
            if ((c == '\n' || c == '\r') && keepLines) {
                flushRun();
                newline();
            } else if (isSpace(c) && collapse) {
                flushRun();
                if (!lineStart_) space_ = true;
            } else {
                run += c;
            }
        }
        flushRun();
    }

    // `data` through its parent's text-transform, going on in the word the text
    // so far may have ended in.
    std::string transformed(const std::string& data, const dom::Element* parent, bool preserve) const {
        const std::string_view transform = styleOf(parent, "text-transform");
        if (transform.empty() || transform == "none") return data;
        htmlayout::layout::TransformContext context;
        for (const dom::Element* el = parent; el && context.lang.empty(); el = el->parentElement()) {
            const std::string& lang = el->getAttribute("lang");
            context.lang = util::toLower(lang.substr(0, lang.find('-')));
        }
        context.insideWord = !space_ && !lineStart_ && required_ == 0 && htmlayout::layout::endsInsideWord(out_);
        context.preservedSpaces = preserve;
        return htmlayout::layout::transformText(data, transform, context).text;
    }

    static bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

    void newline() {
        space_ = false;
        emit("\n");
        lineStart_ = true;
    }
    void lineEnd() {
        space_ = false;
        lineStart_ = true;
    }
    void flushSpace() {
        if (space_) emit(" ");
        space_ = false;
    }
    void require(int lines) { required_ = std::max(required_, lines); }
    void emit(std::string_view s) {
        if (!out_.empty()) out_.append(static_cast<size_t>(required_), '\n');
        required_ = 0;
        out_ += s;
    }

    std::string out_;
    int required_ = 0;       // a pending "required line break count"
    bool space_ = false;     // a collapsed space not yet known to be inside a line
    bool lineStart_ = true;
};

// "The rendered text fragment": text nodes with a <br> for each line break.
std::vector<dom::Node*> renderedFragment(dom::Document* doc, const std::string& s) {
    std::vector<dom::Node*> nodes;
    std::string run;
    const auto flush = [&] {
        if (!run.empty()) nodes.push_back(doc->createTextNode(run));
        run.clear();
    };
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\n' && s[i] != '\r') {
            run += s[i];
            continue;
        }
        if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') ++i;
        flush();
        nodes.push_back(doc->createElement("br"));
    }
    flush();
    return nodes;
}

dom::Node* siblingAt(dom::Node* node, int step) {
    dom::Node* parent = node ? node->parentNode() : nullptr;
    if (!parent) return nullptr;
    const std::vector<dom::Node*>& kids = parent->childNodes();
    const size_t at = childIndexOf(kids, node);
    if (at >= kids.size() || (step < 0 && at == 0) || (step > 0 && at + 1 >= kids.size())) return nullptr;
    return kids[at + static_cast<size_t>(step)];
}

// Joins the text node after `node` onto it, when both are text.
void mergeWithNext(dom::Node* node) {
    dom::Node* next = siblingAt(node, +1);
    if (!node || !next || node->nodeType() != dom::NodeType::Text || next->nodeType() != dom::NodeType::Text) return;
    dom::mergeText(static_cast<dom::TextNode*>(node), static_cast<dom::TextNode*>(next));
}

Value getText(Value self, std::span<const Value>) {
    HostNodeState* st = hostNodeStateOfValue(self);
    if (!st) return ev::undefined();
    if (!st->el) return ev::fromUtf8("");
    if (hostEngine() && st->el->document() && hostIsConnected(st->el))
        hostEngine()->flushLayoutForRead(st->el->document());
    if (!isRendered(st->el)) return ev::fromUtf8(st->el->textContent());
    Collector collector;
    collector.children(st->el);
    return ev::fromUtf8(collector.take());
}

Value setInner(Value self, std::span<const Value> a) {
    const ev::Persistent receiver(self);
    const std::string s = ev::isNull(argAt(a, 0)) ? std::string() : hostDomString(argAt(a, 0));
    HostNodeState* st = hostNodeStateOfValue(receiver.get());
    if (!st || !st->el) return ev::undefined();
    CustomChildrenReplaced custom(st->el);
    if (s.find_first_of("\r\n") == std::string::npos) {
        st->el->setTextContent(s);
    } else {
        st->el->setTextContent("");
        for (dom::Node* n : renderedFragment(st->el->document(), s)) st->el->appendChild(n);
    }
    custom.finish();
    return ev::undefined();
}

Value setOuter(Value self, std::span<const Value> a) {
    const ev::Persistent receiver(self);
    const std::string s = ev::isNull(argAt(a, 0)) ? std::string() : hostDomString(argAt(a, 0));
    HostNodeState* st = hostNodeStateOfValue(receiver.get());
    if (!st || !st->el) return ev::undefined();
    dom::Element* el = st->el;
    dom::Node* parent = el->parentNode();
    if (!parent)
        return ev::throwValue(
            hostMakeDomError("NoModificationAllowedError", "outerText: the element has no parent to replace it in"));
    dom::Node* next = siblingAt(el, +1);
    dom::Node* previous = siblingAt(el, -1);
    std::vector<dom::Node*> nodes = renderedFragment(el->document(), s);
    if (nodes.empty()) nodes.push_back(el->document()->createTextNode(""));
    CustomChildrenReplaced custom(parent);
    for (dom::Node* n : nodes) parent->insertBefore(n, el);
    parent->removeChild(el);
    if (next) mergeWithNext(siblingAt(next, -1));
    if (previous) mergeWithNext(previous);
    custom.finish();
    return ev::undefined();
}

}  // namespace

void decorateInnerText(ObjectBuilder& b) {
    b.accessor("innerText", getText, setInner);
    b.accessor("outerText", getText, setOuter);
}

}  // namespace bro::bronze_host
