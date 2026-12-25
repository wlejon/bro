#include "pdf/write/tags.h"

#include "dom/accessibility.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/paged_content.h"
#include "dom/text_node.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <tuple>

namespace bro::pdf::write {

namespace {

// The parts' names begin apart: before, after, footnote-call, marker.
char letterOf(std::string_view part) { return part.empty() ? '\0' : part[0]; }

bool isDecoration(const dom::Element* el) {
    const std::string& role = el->getAttribute("role");
    return role == "presentation" || role == "none";
}

bool isHidden(const dom::Node* node) {
    const dom::Node* n = node;
    while (n && n->nodeType() != dom::NodeType::Element) n = n->parentNode();
    for (const auto* el = static_cast<const dom::Element*>(n); el; el = el->layoutParent())
        if (el->getAttribute("aria-hidden") == "true") return true;
    return false;
}

std::string displayOf(const dom::Element* el) {
    const auto& style = el->computedStyle();
    const auto it = style.find("display");
    return it == style.end() ? std::string("inline") : std::string(it->second);
}

// Whether it is in a line of text, as a formula is that is no block.
bool isInLine(const dom::Element* el, const std::string& display) {
    return display == "inline" || (dom::isFormula(el) && !display.starts_with("block"));
}

// The structure type of an element; empty for one that only holds others.
std::string typeOf(const dom::Element* el, const std::string& tag) {
    if (isDecoration(el)) return {};
    if (el->getAttribute("role") == "heading") {
        const int level = std::atoi(el->getAttribute("aria-level").c_str());
        return "H" + std::to_string(level > 0 ? std::min(level, 6) : 2);
    }
    if (dom::isFootnote(el)) return "Note";
    static const std::map<std::string, std::string> kTypes = {
        {"h1", "H1"}, {"h2", "H2"}, {"h3", "H3"}, {"h4", "H4"}, {"h5", "H5"}, {"h6", "H6"},
        {"p", "P"}, {"pre", "P"}, {"address", "P"}, {"legend", "P"}, {"summary", "P"},
        {"ul", "L"}, {"ol", "L"}, {"menu", "L"}, {"dl", "L"}, {"li", "LI"}, {"dt", "LI"}, {"dd", "LI"},
        {"table", "Table"}, {"thead", "THead"}, {"tbody", "TBody"}, {"tfoot", "TFoot"}, {"tr", "TR"}, {"th", "TH"},
        {"td", "TD"}, {"caption", "Caption"}, {"figure", "Div"}, {"figcaption", "Caption"},
        {"blockquote", "BlockQuote"}, {"q", "Quote"}, {"code", "Code"},
        {"article", "Art"}, {"section", "Sect"}, {"nav", "Sect"}, {"aside", "Sect"}, {"main", "Sect"},
    };
    const auto it = kTypes.find(tag);
    return it == kTypes.end() ? std::string() : it->second;
}

bool isInline(const std::string& type) { return type == "Quote" || type == "Code"; }

// Types that hold blocks, and no text themselves.
bool holdsBlocks(const std::string& type) {
    return type == "Document" || type == "Sect" || type == "Art" || type == "Div" || type == "BlockQuote";
}

std::string cellAttributes(const dom::Element* cell, bool heads) {
    std::string out;
    const auto span = [&](const char* attribute, const char* name) {
        const int n = std::atoi(cell->getAttribute(attribute).c_str());
        if (n > 1) out += std::string(" /") + name + " " + std::to_string(n);
    };
    span("colspan", "ColSpan");
    span("rowspan", "RowSpan");
    if (heads) {
        const std::string& scope = cell->getAttribute("scope");
        const dom::Element* row = cell->layoutParent();
        const dom::Element* group = row ? row->layoutParent() : nullptr;
        const std::vector<dom::Element*> cells = row ? row->children() : std::vector<dom::Element*>{};
        const bool begins = cells.size() > 1 && cells.front() == cell && cells[1]->tagName() != "TH" &&
                            !(group && group->tagName() == "THEAD");
        const bool ofRow = scope == "row" || scope == "rowgroup" || (scope.empty() && begins);
        out += ofRow ? " /Scope /Row" : " /Scope /Column";
    }
    return out.empty() ? out : "<< /O /Table" + out + " >> ";
}

// How the text of an element runs, as a structure's WritingMode.
std::string_view writingOf(const dom::Element* el) {
    const auto& style = el->computedStyle();
    if (const auto mode = style.find("writing-mode"); mode != style.end()) {
        if (mode->second == "vertical-rl" || mode->second == "sideways-rl") return "TbRl";
        if (mode->second == "vertical-lr" || mode->second == "sideways-lr") return "TbLr";
    }
    const auto direction = style.find("direction");
    return direction != style.end() && direction->second == "rtl" ? "RlTb" : "LrTb";
}

std::string writingAttribute(std::string_view mode) { return "<< /O /Layout /WritingMode /" + std::string(mode) + " >> "; }

} // namespace

// ---- While it is drawn ------------------------------------------------------------

int Tags::subject(const dom::Node* node, std::string_view part) {
    const auto [it, fresh] = known_.try_emplace(std::pair<const dom::Node*, char>(node, letterOf(part)), 0);
    if (!fresh) return it->second;
    if (isHidden(node)) return 0;
    Subject s;
    if (part.empty() && node->nodeType() == dom::NodeType::Element) {
        s.element = static_cast<const dom::Element*>(node);
        if (isDecoration(s.element)) return 0;
        if (s.element->tagName() == "IMG" && s.element->hasAttribute("alt") && s.element->getAttribute("alt").empty()) return 0;
    }
    subjects_.push_back(std::move(s));
    return it->second = int(subjects_.size());
}

void Tags::keep(int key, size_t sheet, int form, const std::vector<Mark>& marks) {
    for (const Mark& m : marks) subjects_[size_t(m.subject) - 1].items.push_back({sheet, form, m.id});
    streams_.push_back({key, marks});
}

int Tags::annotation(const dom::Element* el, bool call, int object, size_t sheet, bool field) {
    const int key = newKey();
    annotationsOf_[std::pair<const dom::Element*, bool>(el, call)].push_back(annotations_.size());
    annotations_.push_back({key, object, sheet, field, false});
    return key;
}

// ---- The structure ------------------------------------------------------------------

int Tags::add(int parent, std::string type, std::string more) {
    const int at = int(nodes_.size());
    Node n;
    n.type = std::move(type);
    n.more = std::move(more);
    n.parent = parent;
    nodes_.push_back(std::move(n));
    if (parent >= 0) nodes_[size_t(parent)].kids.push_back({at, 0});
    return at;
}

int Tags::lineIn(int at, const dom::Element* block) {
    if (!holdsBlocks(nodes_[size_t(at)].type)) return at;
    if (const std::vector<Kid>& kids = nodes_[size_t(at)].kids; !kids.empty() && kids.back().node >= 0)
        if (const int last = kids.back().node; block && nodes_[size_t(last)].block == block) return last;
    const int p = add(at, "P");
    nodes_[size_t(p)].block = block;
    return p;
}

void Tags::put(int at, const dom::Element* block, const dom::Node* node, char part) {
    const auto it = known_.find(std::pair<const dom::Node*, char>(node, part));
    if (it == known_.end() || it->second == 0) return;
    Subject& s = subjects_[size_t(it->second) - 1];
    if (s.items.empty() || s.node >= 0) return;
    s.node = lineIn(at, block);
    nodes_[size_t(s.node)].kids.push_back({-1, it->second});
}

void Tags::putWhole(int at, const dom::Element* block, const dom::Element* el, std::string more) {
    const dom::ControlKind kind = el->controlKind();
    const bool field = kind == dom::ControlKind::Input || kind == dom::ControlKind::Textarea ||
                       kind == dom::ControlKind::Select || kind == dom::ControlKind::Terminal;
    if (!field)
        if (const std::string name = dom::accessibleName(el, el->document()); !name.empty()) more += " /Alt " + textString(name);
    const bool formula = dom::isFormula(el), flows = field || isInLine(el, displayOf(el));
    const bool filled = field && annotationsOf_.count(std::pair<const dom::Element*, bool>(el, false)) != 0;
    const int in = add(flows ? lineIn(at, block) : at,
                       filled ? "Form" : field ? "Span" : formula ? "Formula" : "Figure", std::move(more));
    put(in, block, el, '\0');
    putAnnotations(in, el, false);
}

void Tags::putAnnotations(int at, const dom::Element* el, bool call) {
    const auto it = annotationsOf_.find(std::pair<const dom::Element*, bool>(el, call));
    if (it == annotationsOf_.end()) return;
    for (const size_t k : it->second) {
        if (annotations_[k].placed) continue;
        annotations_[k].placed = true;
        nodes_[size_t(at)].annotations.push_back(k);
    }
}

void Tags::walk(const dom::Element* el, int at, const dom::Element* block, const FrameDocument& frameDocument) {
    const std::string display = displayOf(el);
    if (display == "none" || el->getAttribute("aria-hidden") == "true") return;
    if (dom::pagedRole(el).starts_with("running")) return;
    if (!isInLine(el, display) && display != "contents") block = el;
    const std::string tag = dom::lowerTagName(el);

    std::string more;
    if (const std::string& lang = el->getAttribute("lang"); !lang.empty()) more = " /Lang " + textString(lang);

    if (const auto own = known_.find(std::pair<const dom::Node*, char>(el, '\0')); own != known_.end()) {
        if (own->second != 0) putWhole(at, block, el, std::move(more));
        return;
    }
    const std::string type = typeOf(el, tag);
    std::string attributes;
    // Said where it changes, by what is not inside a line.
    if (const dom::Element* parent = el->layoutParent(); display != "inline" && display != "contents")
        if (const std::string_view mode = writingOf(el); mode != (parent ? writingOf(parent) : std::string_view("LrTb")))
            attributes += writingAttribute(mode);
    if (type == "TD" || type == "TH") attributes += cellAttributes(el, type == "TH");
    if (type == "L")
        attributes += std::string("<< /O /List /ListNumbering /") + (tag == "ol" ? "Decimal" : tag == "dl" ? "None" : "Disc") + " >> ";
    if (!attributes.empty()) more += " /A [ " + attributes + "]";
    if (annotationsOf_.count(std::pair<const dom::Element*, bool>(el, false))) {
        at = add(lineIn(at, block), "Link", more);
        putAnnotations(at, el, false);
    } else if (!type.empty()) {
        at = add(isInline(type) ? lineIn(at, block) : at, type, more);
        if (type == "Note") {
            char id[24];
            std::snprintf(id, sizeof id, "note%08d", at);
            nodes_[size_t(at)].id = id;
        }
        if (type == "LI") {
            const int item = at;
            if (const auto marker = known_.find(std::pair<const dom::Node*, char>(el, 'm'));
                marker != known_.end() && marker->second != 0)
                put(add(item, "Lbl"), block, el, 'm');
            at = add(item, "LBody");
        }
    } else if (!more.empty()) {
        at = display == "inline" ? add(lineIn(at, block), "Span", more) : add(at, "Div", more);
    }

    if (el->iframeDoc() && frameDocument) {
        if (dom::Document* inner = frameDocument(const_cast<dom::Element*>(el)); inner && inner->documentElement())
            walk(inner->documentElement(), at, inner->documentElement(), frameDocument);
        return;
    }
    put(at, block, el, 'm');
    put(at, block, el, 'b');
    for (const dom::Node* child : el->composedChildNodes()) {
        if (child->nodeType() == dom::NodeType::Text) {
            put(at, block, child, '\0');
        } else if (child->nodeType() == dom::NodeType::Element) {
            const auto* e = static_cast<const dom::Element*>(child);
            if (e->hasFootnoteCall()) {
                int call = add(lineIn(at, block), "Reference");
                if (annotationsOf_.count(std::pair<const dom::Element*, bool>(e, true))) call = add(call, "Link");
                put(call, block, e, 'f');
                putAnnotations(call, e, true);
            }
            walk(e, at, block, frameDocument);
        }
    }
    put(at, block, el, 'a');
}

void Tags::putRest() {
    for (size_t k = 0; k < subjects_.size(); ++k) {
        if (subjects_[k].items.empty() || subjects_[k].node >= 0) continue;
        const int in = add(0, subjects_[k].element ? "Figure" : "P");
        subjects_[k].node = in;
        nodes_[size_t(in)].kids.push_back({-1, int(k) + 1});
    }
    for (size_t k = 0; k < annotations_.size(); ++k) {
        if (annotations_[k].placed) continue;
        annotations_[k].placed = true;
        const int in = add(add(0, "P"), annotations_[k].field ? "Form" : "Link");
        nodes_[size_t(in)].annotations.push_back(k);
    }
}

// Whether anything is in it. A row that has something keeps all its cells.
bool Tags::settle(int node) {
    Node& n = nodes_[size_t(node)];
    bool shown = !n.annotations.empty();
    for (const Kid& k : n.kids)
        if (k.node < 0 || settle(k.node)) shown = true;
    if (shown && n.type == "TR")
        for (const Kid& k : n.kids)
            if (k.node >= 0) nodes_[size_t(k.node)].shown = true;
    return n.shown = shown;
}

bool Tags::accessible() const {
    // What each may be in; and those that hold nothing else.
    static const std::map<std::string, std::vector<std::string>> kIn = {
        {"THead", {"Table"}}, {"TBody", {"Table"}}, {"TFoot", {"Table"}}, {"TR", {"Table", "THead", "TBody", "TFoot"}},
        {"TH", {"TR"}},       {"TD", {"TR"}},       {"LI", {"L"}},        {"LBody", {"LI"}}};
    static const std::map<std::string, std::vector<std::string>> kHolds = {
        {"Table", {"TR", "THead", "TBody", "TFoot", "Caption"}}, {"THead", {"TR"}}, {"TBody", {"TR"}}, {"TFoot", {"TR"}},
        {"TR", {"TH", "TD"}}, {"L", {"L", "LI", "Caption"}}, {"LI", {"Lbl", "LBody"}}};
    const auto allows = [](const std::map<std::string, std::vector<std::string>>& laws, const std::string& of, const std::string& type) {
        const auto law = laws.find(of);
        return law == laws.end() || std::find(law->second.begin(), law->second.end(), type) != law->second.end();
    };
    int last = 0;
    for (const Node& n : nodes_) {
        if (!n.shown) continue;
        if ((n.type == "Figure" || n.type == "Formula") && n.more.find("/Alt ") == std::string::npos) return false;
        if (n.type.size() == 2 && n.type[0] == 'H' && n.type[1] >= '1' && n.type[1] <= '6') {
            if (n.type[1] - '0' > last + 1) return false;
            last = n.type[1] - '0';
        }
        if (!allows(kIn, n.type, n.parent < 0 ? std::string() : nodes_[size_t(n.parent)].type)) return false;
        if (kHolds.count(n.type) && !n.annotations.empty()) return false;
        for (const Kid& k : n.kids) {
            if (k.node >= 0 && !nodes_[size_t(k.node)].shown) continue;
            if (!allows(kHolds, n.type, k.node < 0 ? std::string() : nodes_[size_t(k.node)].type)) return false;
        }
    }
    return true;
}

int Tags::write(Doc& doc,const dom::Element* root, const std::vector<int>& pages, const FrameDocument& frameDocument) {
    const int tree = doc.reserve();
    add(-1, "Document");
    walk(root, 0, root, frameDocument);
    putRest();
    settle(0);
    nodes_[0].shown = true;
    for (Node& n : nodes_)
        if (n.shown) n.object = doc.reserve();

    std::map<int, std::string> back;   // the parent tree: by key, what holds it
    std::string ids;
    for (const Node& n : nodes_) {
        if (!n.shown) continue;
        int page = -1;                 // the one numbers alone are on
        std::string kids;
        for (const Kid& k : n.kids) {
            if (k.node >= 0) {
                if (nodes_[size_t(k.node)].shown) kids += Doc::ref(nodes_[size_t(k.node)].object) + " ";
                continue;
            }
            std::vector<Item> items = subjects_[size_t(k.subject) - 1].items;
            std::sort(items.begin(), items.end(),
                      [](const Item& a, const Item& b) { return std::tie(a.sheet, a.mark) < std::tie(b.sheet, b.mark); });
            for (const Item& i : items) {
                if (page < 0) page = int(i.sheet);
                if (page == int(i.sheet) && i.form == 0) {
                    kids += std::to_string(i.mark) + " ";
                    continue;
                }
                kids += "<< /Type /MCR /Pg " + Doc::ref(pages[i.sheet]);
                if (i.form != 0) kids += " /Stm " + Doc::ref(i.form);
                kids += " /MCID " + std::to_string(i.mark) + " >> ";
            }
        }
        for (const size_t k : n.annotations) {
            const Annotation& a = annotations_[k];
            back[a.key] = Doc::ref(n.object);
            kids += "<< /Type /OBJR /Pg " + Doc::ref(pages[a.sheet]) + " /Obj " + Doc::ref(a.object) + " >> ";
        }
        std::string body = "<< /Type /StructElem /S /" + n.type + " /P " +
                           Doc::ref(n.parent < 0 ? tree : nodes_[size_t(n.parent)].object) + n.more;
        if (!n.id.empty()) {
            body += " /ID (" + n.id + ")";
            ids += "(" + n.id + ") " + Doc::ref(n.object) + " ";
        }
        if (page >= 0) body += " /Pg " + Doc::ref(pages[size_t(page)]);
        if (!kids.empty()) body += " /K [ " + kids + "]";
        doc.set(n.object, body + " >>");
    }

    for (const Stream& s : streams_) {
        std::vector<int> owners;
        for (const Mark& m : s.marks) {
            if (owners.size() <= size_t(m.id)) owners.resize(size_t(m.id) + 1, 0);
            owners[size_t(m.id)] = nodes_[size_t(subjects_[size_t(m.subject) - 1].node)].object;
        }
        std::string list = "[ ";
        for (const int object : owners) list += object ? Doc::ref(object) + " " : std::string("null ");
        back[s.key] = list + "]";
    }
    std::string nums;
    for (const auto& [key, value] : back) nums += std::to_string(key) + " " + value + " ";
    const int parents = doc.add("<< /Nums [ " + nums + "] >>");
    std::string body = "<< /Type /StructTreeRoot /K " + Doc::ref(nodes_[0].object) + " /ParentTree " + Doc::ref(parents) +
                       " /ParentTreeNextKey " + std::to_string(nextKey_);
    if (!ids.empty()) body += " /IDTree << /Names [ " + ids + "] >>";
    doc.set(tree, body + " >>");
    return tree;
}

} // namespace bro::pdf::write
