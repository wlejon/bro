// The table interfaces (HTML §4.9): HTMLTableElement's caption, sections and
// rows, HTMLTableSectionElement's rows, HTMLTableRowElement's cells and
// indices, HTMLTableCellElement's cellIndex, and the methods that insert and
// delete them. Only HTML elements count as parts of a table.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_numeric.h"
#include "bronze_host/host_reflect.h"
#include "bronze_host/host_values.h"

#include "dom/document.h"
#include "dom/element.h"

#include <algorithm>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace bro::bronze_host {

namespace {

using Elements = std::vector<dom::Element*>;

// `names` are in the engine's upper case.
bool isHtml(const dom::Node* n, std::initializer_list<std::string_view> names) {
    if (!n || n->nodeType() != dom::NodeType::Element) return false;
    const auto* el = static_cast<const dom::Element*>(n);
    if (el->ns() != dom::Element::Namespace::HTML) return false;
    std::string tag = el->tagName();
    for (char& c : tag)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return std::find(names.begin(), names.end(), std::string_view(tag)) != names.end();
}

void childrenNamed(const dom::Node* parent, std::initializer_list<std::string_view> names, Elements& out) {
    if (!parent) return;
    for (dom::Node* n : parent->childNodes())
        if (isHtml(n, names)) out.push_back(static_cast<dom::Element*>(n));
}

Elements childrenNamed(const dom::Node* parent, std::initializer_list<std::string_view> names) {
    Elements out;
    childrenNamed(parent, names, out);
    return out;
}

dom::Element* firstNamed(const dom::Node* parent, std::string_view name) {
    for (dom::Node* n : parent->childNodes())
        if (isHtml(n, {name})) return static_cast<dom::Element*>(n);
    return nullptr;
}

// The rows of a table: those of its <thead>s, then its own and its <tbody>s',
// then its <tfoot>s'.
Elements tableRows(const dom::Node* table) {
    Elements out;
    if (!table) return out;
    for (dom::Element* head : childrenNamed(table, {"THEAD"})) childrenNamed(head, {"TR"}, out);
    for (dom::Element* el : childrenNamed(table, {"TR", "TBODY"})) {
        if (isHtml(el, {"TR"})) out.push_back(el);
        else childrenNamed(el, {"TR"}, out);
    }
    for (dom::Element* foot : childrenNamed(table, {"TFOOT"})) childrenNamed(foot, {"TR"}, out);
    return out;
}

// Changes when the rows may have: the child lists of the table and its
// sections.
uint64_t rowsVersion(const dom::Node* table) {
    if (!table) return ~uint64_t{0};
    uint64_t v = table->childListVersion() + 1;
    for (const dom::Node* n : table->childNodes())
        if (isHtml(n, {"THEAD", "TBODY", "TFOOT"})) v = v * 1099511628211ull + n->childListVersion() + 1;
    return v;
}

Value indexSizeError(const char* what) {
    return ev::throwValue(hostMakeDomError("IndexSizeError", std::string(what) + ": the index is out of range"));
}

void insert(dom::Node* parent, dom::Element* child, dom::Node* before) { hostInsertNode(parent, child, before); }

void remove(dom::Element* el) {
    if (el && el->parentNode()) hostRemoveNode(el);
}

dom::Element* create(dom::Element* like, const char* tag) { return like->document()->createElement(tag); }

dom::Element* selfElement(Value self) {
    HostNodeState* st = hostNodeStateOfValue(self);
    return st ? st->el : nullptr;
}

// An accessor for a cached live collection of the receiver's.
void collection(ObjectBuilder& b, const char* name, Elements (*items)(const dom::Node*),
                uint64_t (*version)(const dom::Node*)) {
    b.accessor(
        name,
        [name, items, version](Value self, std::span<const Value>) -> Value {
            HostNodeState* st = hostNodeStateOfValue(self);
            if (!st || !st->el) return ev::undefined();
            return hostCachedMember(st, name, [&] {
                StateRef ref(st);
                return makeLiveCollection([ref, items] { return items(ref->node); }, CollectionKind::HTMLCollection,
                                          [ref, version] { return version(ref->node); });
            });
        },
        nullptr);
}

uint64_t ownVersion(const dom::Node* node) { return node ? node->childListVersion() : ~uint64_t{0}; }

int32_t indexArg(std::span<const Value> a) { return a.empty() || ev::isUndefined(a[0]) ? -1 : jsToInt32(hostNumber(a[0])); }

// delete*(index) over `items`: -1 is the last, and nothing when there is none.
Value removeAt(const Elements& items, int32_t index, const char* what) {
    if (index < -1 || index >= static_cast<int32_t>(items.size())) return indexSizeError(what);
    if (items.empty()) return ev::undefined();
    remove(index == -1 ? items.back() : items[static_cast<size_t>(index)]);
    return ev::undefined();
}

// Where a <thead> goes: before the first child that is neither a caption nor
// a colgroup.
dom::Node* headPlace(dom::Element* table) {
    for (dom::Node* n : table->childNodes())
        if (n->nodeType() == dom::NodeType::Element && !isHtml(n, {"CAPTION", "COLGROUP"})) return n;
    return nullptr;
}

bool holds(const dom::Node* ancestor, const dom::Node* node) {
    for (; node; node = node->parentNode())
        if (node == ancestor) return true;
    return false;
}

enum class Part { Caption, Head, Foot };

constexpr const char* partTag(Part p) { return p == Part::Caption ? "CAPTION" : p == Part::Head ? "THEAD" : "TFOOT"; }
constexpr const char* partName(Part p) { return p == Part::Caption ? "caption" : p == Part::Head ? "thead" : "tfoot"; }

void placePart(dom::Element* table, dom::Element* part, Part kind) {
    insert(table, part,
           kind == Part::Head      ? headPlace(table)
           : kind == Part::Caption ? (table->childNodes().empty() ? nullptr : table->childNodes().front())
                                   : nullptr);
}

void part(ObjectBuilder& b, const char* idl, const char* createName, const char* deleteName, Part kind) {
    b.accessor(
        idl,
        [kind](Value self, std::span<const Value>) -> Value {
            dom::Element* table = selfElement(self);
            return table ? hostElementValue(firstNamed(table, partTag(kind))) : ev::undefined();
        },
        [kind, idl](Value self, std::span<const Value> a) -> Value {
            const Value v = argAt(a, 0);
            dom::Element* table = selfElement(self);
            if (!table) return ev::undefined();
            dom::Element* fresh = hostElementOf(v);
            if (!ev::isNull(v) && !ev::isUndefined(v)) {
                // The wrong interface is a TypeError; the right one with the
                // wrong name (a <tbody> as tHead) a HierarchyRequestError.
                if (!(kind == Part::Caption ? isHtml(fresh, {"CAPTION"}) : isHtml(fresh, {"THEAD", "TBODY", "TFOOT"})))
                    return ev::throwTypeError(std::string("HTMLTableElement.") + idl + ": not an element of that kind");
                if (!isHtml(fresh, {partTag(kind)}) || holds(fresh, table))
                    return ev::throwValue(hostMakeDomError("HierarchyRequestError",
                                                           std::string("HTMLTableElement.") + idl +
                                                               ": the element cannot go there"));
            }
            remove(firstNamed(table, partTag(kind)));
            if (fresh) placePart(table, fresh, kind);
            return ev::undefined();
        });
    b.def(createName, 0, [kind](Value self, std::span<const Value>) -> Value {
        dom::Element* table = selfElement(self);
        if (!table) return ev::throwTypeError("Illegal invocation");
        if (dom::Element* had = firstNamed(table, partTag(kind))) return hostElementValue(had);
        dom::Element* fresh = create(table, partName(kind));
        placePart(table, fresh, kind);
        return hostElementValue(fresh);
    });
    b.def(deleteName, 0, [kind](Value self, std::span<const Value>) -> Value {
        if (dom::Element* table = selfElement(self)) remove(firstNamed(table, partTag(kind)));
        return ev::undefined();
    });
}

Elements sectionRows(const dom::Node* section) { return childrenNamed(section, {"TR"}); }
Elements rowCells(const dom::Node* row) { return childrenNamed(row, {"TD", "TH"}); }
Elements bodies(const dom::Node* table) { return childrenNamed(table, {"TBODY"}); }

double indexIn(const Elements& items, const dom::Element* el) {
    const auto it = std::find(items.begin(), items.end(), el);
    return it == items.end() ? -1.0 : static_cast<double>(it - items.begin());
}

}  // namespace

void decorateTableProto(ObjectBuilder& b) {
    part(b, "caption", "createCaption", "deleteCaption", Part::Caption);
    part(b, "tHead", "createTHead", "deleteTHead", Part::Head);
    part(b, "tFoot", "createTFoot", "deleteTFoot", Part::Foot);
    collection(b, "tBodies", bodies, ownVersion);
    collection(b, "rows", tableRows, rowsVersion);
    b.def("createTBody", 0, [](Value self, std::span<const Value>) -> Value {
        dom::Element* table = selfElement(self);
        if (!table) return ev::throwTypeError("Illegal invocation");
        dom::Element* fresh = create(table, "tbody");
        const Elements had = bodies(table);
        dom::Node* after = nullptr;
        if (!had.empty()) {
            const std::vector<dom::Node*>& kids = table->childNodes();
            const size_t at = childIndexOf(kids, had.back());
            if (at + 1 < kids.size()) after = kids[at + 1];
        }
        insert(table, fresh, after);
        return hostElementValue(fresh);
    });
    b.def("insertRow", 0, [](Value self, std::span<const Value> a) -> Value {
        const int32_t index = indexArg(a);
        dom::Element* table = selfElement(self);
        if (!table) return ev::throwTypeError("Illegal invocation");
        const Elements rows = tableRows(table);
        if (index < -1 || index > static_cast<int32_t>(rows.size())) return indexSizeError("insertRow");
        dom::Element* row = create(table, "tr");
        if (rows.empty()) {
            const Elements had = bodies(table);
            dom::Element* body = had.empty() ? create(table, "tbody") : had.back();
            insert(body, row, nullptr);
            if (had.empty()) insert(table, body, nullptr);
        } else if (index == -1 || index == static_cast<int32_t>(rows.size())) {
            insert(rows.back()->parentNode(), row, nullptr);
        } else {
            dom::Element* before = rows[static_cast<size_t>(index)];
            insert(before->parentNode(), row, before);
        }
        return hostElementValue(row);
    });
    b.def("deleteRow", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty()) return ev::throwTypeError("deleteRow: 1 argument required");
        const int32_t index = jsToInt32(hostNumber(a[0]));
        dom::Element* table = selfElement(self);
        return table ? removeAt(tableRows(table), index, "deleteRow") : ev::undefined();
    });
}

// insertRow / insertCell on a list of the element's own children.
static Value insertAt(Value self, std::span<const Value> a, Elements (*items)(const dom::Node*), const char* tag,
                      const char* what) {
    const int32_t index = indexArg(a);
    dom::Element* parent = selfElement(self);
    if (!parent) return ev::throwTypeError("Illegal invocation");
    const Elements had = items(parent);
    if (index < -1 || index > static_cast<int32_t>(had.size())) return indexSizeError(what);
    dom::Element* fresh = create(parent, tag);
    insert(parent, fresh,
           index == -1 || index == static_cast<int32_t>(had.size()) ? nullptr : had[static_cast<size_t>(index)]);
    return hostElementValue(fresh);
}

void decorateTableSectionProto(ObjectBuilder& b) {
    collection(b, "rows", sectionRows, ownVersion);
    b.def("insertRow", 0, [](Value self, std::span<const Value> a) -> Value {
        return insertAt(self, a, sectionRows, "tr", "insertRow");
    });
    b.def("deleteRow", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty()) return ev::throwTypeError("deleteRow: 1 argument required");
        const int32_t index = jsToInt32(hostNumber(a[0]));
        dom::Element* section = selfElement(self);
        return section ? removeAt(sectionRows(section), index, "deleteRow") : ev::undefined();
    });
}

void decorateTableRowProto(ObjectBuilder& b) {
    collection(b, "cells", rowCells, ownVersion);
    b.accessor(
        "rowIndex",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* row = selfElement(self);
            if (!row) return ev::undefined();
            const dom::Node* table = row->parentNode();
            if (isHtml(table, {"THEAD", "TBODY", "TFOOT"})) table = table->parentNode();
            return ev::fromDouble(isHtml(table, {"TABLE"}) ? indexIn(tableRows(table), row) : -1.0);
        },
        nullptr);
    b.accessor(
        "sectionRowIndex",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* row = selfElement(self);
            if (!row) return ev::undefined();
            const dom::Node* parent = row->parentNode();
            if (isHtml(parent, {"TABLE"})) return ev::fromDouble(indexIn(tableRows(parent), row));
            return ev::fromDouble(isHtml(parent, {"THEAD", "TBODY", "TFOOT"}) ? indexIn(sectionRows(parent), row) : -1.0);
        },
        nullptr);
    b.def("insertCell", 0, [](Value self, std::span<const Value> a) -> Value {
        return insertAt(self, a, rowCells, "td", "insertCell");
    });
    b.def("deleteCell", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty()) return ev::throwTypeError("deleteCell: 1 argument required");
        const int32_t index = jsToInt32(hostNumber(a[0]));
        dom::Element* row = selfElement(self);
        return row ? removeAt(rowCells(row), index, "deleteCell") : ev::undefined();
    });
}

void decorateTableCellProto(ObjectBuilder& b) {
    b.accessor(
        "cellIndex",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* cell = selfElement(self);
            if (!cell) return ev::undefined();
            const dom::Node* row = cell->parentNode();
            return ev::fromDouble(isHtml(row, {"TR"}) ? indexIn(rowCells(row), cell) : -1.0);
        },
        nullptr);
}

}  // namespace bro::bronze_host
