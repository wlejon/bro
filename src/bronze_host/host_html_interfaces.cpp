#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_attr_elements.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_canvas2d.h"
#include "bronze_host/host_canvas_path2d.h"
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_shadow_dom.h"
#include "bronze_host/host_template.h"
#include "bronze_host/host_iframe.h"
#include "bronze_host/host_appview.h"
#include "bronze_host/host_element_video.h"
#include "bronze_host/host_element_terminal.h"
#include "bronze_host/host_extensions.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_form_element.h"
#include "bronze_host/host_form_objects.h"
#include "bronze_host/host_html_globals.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_reflect.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_svg_interfaces.h"
#include "bronze_host/host_trusted_types.h"
#include "bronze_host/host_url_reflect.h"
#include "bronze_host/host_validity_state.h"
#include "bronze_host/host_values.h"
#include "engine/engine.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/text_node.h"
#include "util/remote_asset.h"

#include <cctype>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <unordered_map>
#include <unordered_set>

namespace bro::bronze_host {

void decorateElementProto(ObjectBuilder& b);
void installNodeTree(ObjectBuilder& b);
Value constructCustomElementBase(Value newObject);

namespace {

struct HtmlInterfaceState {
    void (*remoteViewProtoDecorator)(ObjectBuilder&) = nullptr;
    std::unordered_set<ev::Realm*> remoteViewDecoratedRealms;
};

HtmlInterfaceState& htmlInterfaceState() {
    return hostContext().slot<HtmlInterfaceState>(HostSlot::HtmlInterfaces);
}

void applyRemoteViewDecorator(ObjectBuilder& b) {
    auto& st = htmlInterfaceState();
    if (st.remoteViewProtoDecorator) {
        st.remoteViewProtoDecorator(b);
        st.remoteViewDecoratedRealms.insert(ev::currentRealm());
    }
}

HostClass g_nodeClass;
HostClass g_documentClass;
HostClass g_htmlDocumentClass;
HostClass g_xmlDocumentClass;
HostClass g_documentTypeClass;
HostClass g_domImplementationClass;
HostClass g_elementClass;
HostClass g_htmlElementClass;
HostClass g_characterDataClass;
HostClass g_textClass;
HostClass g_cdataSectionClass;
HostClass g_commentClass;
HostClass g_processingInstructionClass;
HostClass g_documentFragmentClass;

HostClass g_htmlCanvasElementClass;
HostClass g_htmlDivElementClass;
HostClass g_htmlInputElementClass;
HostClass g_htmlSelectElementClass;
HostClass g_htmlTextAreaElementClass;
HostClass g_htmlButtonElementClass;
HostClass g_htmlScriptElementClass;
HostClass g_htmlStyleElementClass;
HostClass g_htmlAnchorElementClass;
HostClass g_htmlAreaElementClass;
HostClass g_htmlSpanElementClass;
HostClass g_htmlParagraphElementClass;
HostClass g_htmlTableElementClass;
HostClass g_htmlTableRowElementClass;
HostClass g_htmlTableCellElementClass;
HostClass g_htmlUListElementClass;
HostClass g_htmlLIElementClass;
HostClass g_htmlFormElementClass;
HostClass g_htmlIFrameElementClass;
HostClass g_htmlAppViewElementClass;
HostClass g_htmlHeadingElementClass;
HostClass g_htmlOptionElementClass;
HostClass g_htmlTemplateElementClass;
HostClass g_htmlDialogElementClass;
HostClass g_htmlHtmlElementClass;
HostClass g_htmlBodyElementClass;
HostClass g_htmlMediaElementClass;
HostClass g_htmlVideoElementClass;
HostClass g_htmlAudioElementClass;
HostClass g_htmlDetailsElementClass;
HostClass g_htmlTerminalElementClass;
HostClass g_htmlRemoteViewElementClass;

// `new Option(text, value, defaultSelected, selected)`, the legacy factory:
// an <option> holding `text`, with `value` when one is given.
Value optionConstructor(Value self, std::span<const Value> a) {
    if (constructsCustomizedBuiltin(self)) return constructCustomizedBuiltin(self);
    // The calling compartment's document, never another's.
    dom::Document* doc = currentHostDocument();
    if (!doc) return ev::throwError("new Option(): the engine has no document");
    dom::Element* el = doc->createElement("option");
    if (!el) return ev::throwError("new Option(): the document refused an <option>");
    if (!a.empty() && !a[0].isUndefined()) {
        std::string text = hostDomString(a[0]);
        if (!text.empty()) el->appendChild(doc->createTextNode(text));
    }
    if (a.size() > 1 && !a[1].isUndefined()) el->setAttribute("value", hostDomString(a[1]));
    const bool defaultSelected = a.size() > 2 && ev::toBool(a[2]);
    const bool selected = a.size() > 3 && ev::toBool(a[3]);
    if (defaultSelected) el->setAttribute("selected", "");
    // Whether it is selected now, with `selected` still to follow the attribute.
    if (selected != defaultSelected) el->ensureControlState().selected = selected ? 1 : 0;
    return hostElementValue(el);
}

// HTMLScriptElement.supports(type): the kinds of script there are.
Value scriptSupports(Value, std::span<const Value> a) {
    const std::string type = hostDomString(argAt(a, 0));
    return ev::fromBool(type == "classic" || type == "module" || type == "importmap");
}

Value audioConstructor(Value self, std::span<const Value> a) {
    if (!ev::isObject(self)) return ev::throwTypeError("Audio is a constructor: call it with new");
    if (constructsCustomizedBuiltin(self)) return constructCustomizedBuiltin(self);
    dom::Document* doc = currentHostDocument();
    if (!doc) return ev::throwError("new Audio(): the engine has no document");
    dom::Element* el = doc->createElement("audio");
    if (!el) return ev::throwError("new Audio(): the document refused an <audio>");
    el->setAttribute("preload", "auto");
    if (!a.empty() && !a[0].isUndefined()) {
        setMediaSource(el, ev::toUtf8(a[0]));
    }
    return hostElementValue(el);
}

// The rest of the per-tag HTML*Element interfaces, one level under
// HTMLElement. Each names the tags it wraps, comma-separated.
struct ExtraTagDef {
    const char* name;
    const char* tags;
    void (*decorator)(ObjectBuilder&) = nullptr;
};
constexpr ExtraTagDef kExtraTags[] = {
    {"HTMLBRElement", "br"},
    {"HTMLBaseElement", "base"},
    {"HTMLDListElement", "dl"},
    {"HTMLDataElement", "data"},
    {"HTMLDataListElement", "datalist", decorateDataListProto},
    {"HTMLDirectoryElement", "dir"},
    {"HTMLEmbedElement", "embed", decorateEmbedProto},
    {"HTMLFieldSetElement", "fieldset", decorateFieldsetProto},
    {"HTMLFontElement", "font"},
    {"HTMLFrameElement", "frame"},
    {"HTMLFrameSetElement", "frameset", decorateWindowReflectingProto},
    {"HTMLHRElement", "hr"},
    {"HTMLHeadElement", "head"},
    {"HTMLLabelElement", "label", decorateLabelProto},
    {"HTMLLegendElement", "legend", decorateFormOwner},
    {"HTMLLinkElement", "link"},
    {"HTMLMapElement", "map"},
    {"HTMLMarqueeElement", "marquee"},
    {"HTMLMenuElement", "menu"},
    {"HTMLMetaElement", "meta"},
    {"HTMLMeterElement", "meter", decorateMeterProto},
    {"HTMLModElement", "del,ins"},
    {"HTMLOListElement", "ol"},
    {"HTMLObjectElement", "object", decorateObjectProto},
    {"HTMLOptGroupElement", "optgroup"},
    {"HTMLOutputElement", "output", decorateOutputProto},
    {"HTMLParamElement", "param"},
    {"HTMLPictureElement", "picture"},
    {"HTMLPreElement", "pre,listing,xmp"},
    {"HTMLProgressElement", "progress", decorateProgressProto},
    {"HTMLQuoteElement", "blockquote,q"},
    {"HTMLSelectedContentElement", "selectedcontent"},
    {"HTMLSlotElement", "slot", decorateSlotProto},
    {"HTMLSourceElement", "source"},
    {"HTMLTableCaptionElement", "caption"},
    {"HTMLTableColElement", "col,colgroup"},
    {"HTMLTableSectionElement", "thead,tbody,tfoot", decorateTableSectionProto},
    {"HTMLTimeElement", "time"},
    {"HTMLTitleElement", "title", decorateTitleProto},
    {"HTMLTrackElement", "track"},
    {"HTMLUnknownElement", ""},
};
// HTML's elements with no interface of their own.
constexpr const char* kPlainTags[] = {
    "abbr", "acronym", "address", "article", "aside", "b", "basefont", "bdi", "bdo", "big", "center", "cite", "code",
    "dd", "dfn", "dt", "em", "figcaption", "figure", "footer", "header", "hgroup", "i", "kbd", "main", "mark", "nav",
    "nobr", "noembed", "noframes", "noscript", "plaintext", "rb", "rp", "rt", "rtc", "ruby", "s", "samp", "search",
    "section", "small", "strike", "strong", "sub", "summary", "sup", "tt", "u", "var", "wbr"};
const HostClass* g_unknownElementClass = nullptr;
HostClass g_extraTagClasses[sizeof(kExtraTags) / sizeof(kExtraTags[0])];
std::unordered_map<std::string, const HostClass*>* g_extraTagByName = nullptr;

// MathML elements are Elements branded by their namespace; the SVG
// interfaces are host_svg_interfaces.cpp.
HostClass g_mathMLElementClass;
HostClass g_mathMLAnchorElementClass;
// Platform brands for objects the host builds as plain objects — the 2D
// context, drag / clipboard dataTransfer, AudioDestinationNode — so
// `ctx instanceof CanvasRenderingContext2D` holds and the names exist.
HostClass g_dataTransferClass;
HostClass g_audioDestinationNodeClass;

Value illegalConstructor(Value, std::span<const Value>) {
    return ev::throwTypeError("Illegal constructor");
}

// Of the interfaces under HTMLElement: only a customized built-in's super()
// has an element to answer with.
Value htmlConstructor(Value self, std::span<const Value>) { return constructCustomizedBuiltin(self); }

struct ConstDef { const char* name; double val; };
static const ConstDef kNodeConstants[] = {
    {"ELEMENT_NODE", 1},
    {"ATTRIBUTE_NODE", 2},
    {"TEXT_NODE", 3},
    {"CDATA_SECTION_NODE", 4},
    {"ENTITY_REFERENCE_NODE", 5},
    {"ENTITY_NODE", 6},
    {"PROCESSING_INSTRUCTION_NODE", 7},
    {"COMMENT_NODE", 8},
    {"DOCUMENT_NODE", 9},
    {"DOCUMENT_TYPE_NODE", 10},
    {"DOCUMENT_FRAGMENT_NODE", 11},
    {"NOTATION_NODE", 12},
    {"DOCUMENT_POSITION_DISCONNECTED", 1},
    {"DOCUMENT_POSITION_PRECEDING", 2},
    {"DOCUMENT_POSITION_FOLLOWING", 4},
    {"DOCUMENT_POSITION_CONTAINS", 8},
    {"DOCUMENT_POSITION_CONTAINED_BY", 16},
    {"DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC", 32},
};
static const ConstDef kMediaConstants[] = {
    {"NETWORK_EMPTY", 0}, {"NETWORK_IDLE", 1},     {"NETWORK_LOADING", 2},     {"NETWORK_NO_SOURCE", 3},
    {"HAVE_NOTHING", 0},  {"HAVE_METADATA", 1},    {"HAVE_CURRENT_DATA", 2},   {"HAVE_FUTURE_DATA", 3},
    {"HAVE_ENOUGH_DATA", 4},
};

void decorateNodeProto(ObjectBuilder& b) {
    for (const auto& c : kNodeConstants) {
        b.set(c.name, ev::fromDouble(c.val));
    }
    // The EventTarget methods of every node, over the engine's own dispatch:
    // one function each, so two nodes' `addEventListener` are the same value.
    installEventTarget(b, nullptr, "Node");
    installNodeTree(b);
}

}  // namespace

const HostClass& nodeHostClass() { return g_nodeClass; }
const HostClass& documentHostClass() { return g_documentClass; }
const HostClass& elementHostClass() { return g_elementClass; }
const HostClass& htmlElementHostClass() { return g_htmlElementClass; }
const HostClass& characterDataHostClass() { return g_characterDataClass; }
const HostClass& textHostClass() { return g_textClass; }
const HostClass& cdataSectionHostClass() { return g_cdataSectionClass; }
const HostClass& commentHostClass() { return g_commentClass; }
const HostClass& processingInstructionHostClass() { return g_processingInstructionClass; }
const HostClass& documentFragmentHostClass() { return g_documentFragmentClass; }
const HostClass& documentTypeHostClass() { return g_documentTypeClass; }
const HostClass& domImplementationHostClass() { return g_domImplementationClass; }

Value documentInterfaceProto(const dom::Document* doc) {
    return (doc && doc->isXml() ? g_xmlDocumentClass : g_htmlDocumentClass).prototype();
}

// to[name] = the own property descriptor of from[name], when it has one.
static void copyOwnProperty(Value fromIn, Value toIn, const char* name) {
    ev::Persistent from(fromIn), to(toIn);
    ev::GlobalValue objectG = ev::globalValue("Object");
    if (!objectG.found || !ev::isObject(objectG.value)) return;
    ev::Persistent object(objectG.value);
    ev::Persistent getDesc(ev::getProperty(object.get(), "getOwnPropertyDescriptor"));
    ev::Persistent define(ev::getProperty(object.get(), "defineProperty"));
    ev::Persistent key(ev::fromUtf8(name));
    if (!ev::isFunction(getDesc.get()) || !ev::isFunction(define.get())) return;
    const Value getArgs[2] = {from.get(), key.get()};
    ev::CallResult desc = ev::call(getDesc.get(), object.get(), std::span<const Value>(getArgs, 2));
    if (desc.thrown || !ev::isObject(desc.value)) return;
    ev::Persistent descP(desc.value);
    const Value defArgs[3] = {to.get(), key.get(), descP.get()};
    ev::call(define.get(), object.get(), std::span<const Value>(defArgs, 3));
}

// Node is an EventTarget (`node instanceof EventTarget`): its prototype and
// constructor sit on EventTarget's (bronze's builtin).
void chainNodeOntoEventTarget() {
    ev::GlobalValue et = ev::globalValue("EventTarget");
    if (!et.found || !ev::isFunction(et.value)) return;
    ev::Persistent etCtor(et.value);
    ev::Persistent etProto(ev::getProperty(etCtor.get(), "prototype"));
    if (!ev::isObject(etProto.get())) return;
    ev::Persistent nodeProto(g_nodeClass.prototype());
    ev::setPrototype(nodeProto.get(), etProto.get());
    ev::Persistent nodeCtor(g_nodeClass.constructor());
    ev::setPrototype(nodeCtor.get(), etCtor.get());
}

void installHtmlInterfaces() {
    // Once per realm: each compartment has its own classes (HostClass keeps
    // one constructor and prototype per realm).
    if (!firstInRealm(&g_nodeClass)) return;

    // 1. Node
    g_nodeClass.install("Node", 0, illegalConstructor, decorateNodeProto);
    for (const auto& c : kNodeConstants) {
        g_nodeClass.setStatic(c.name, ev::fromDouble(c.val));
    }

    // CharacterData
    g_characterDataClass.install("CharacterData", 0, illegalConstructor, decorateCharacterDataProto);
    g_characterDataClass.inherit(g_nodeClass);

    // Text
    g_textClass.install("Text", 0, [](Value, std::span<const Value> a) -> Value {
        std::string data = hasArg(a, 0) ? hostDomString(a[0]) : std::string();
        dom::Document* doc = currentHostDocument();
        if (!doc) return ev::throwTypeError("No active document");
        auto* t = doc->createTextNode(data);
        return hostNodeValue(t);
    }, decorateTextProto);
    g_textClass.inherit(g_characterDataClass);
    g_cdataSectionClass.install("CDATASection", 0, illegalConstructor, nullptr);
    g_cdataSectionClass.inherit(g_textClass);
    g_processingInstructionClass.install("ProcessingInstruction", 0, illegalConstructor,
                                         decorateProcessingInstructionProto);
    g_processingInstructionClass.inherit(g_characterDataClass);

    // Comment
    g_commentClass.install("Comment", 0, [](Value, std::span<const Value> a) -> Value {
        std::string data = hasArg(a, 0) ? hostDomString(a[0]) : std::string();
        dom::Document* doc = currentHostDocument();
        if (!doc) return ev::throwTypeError("No active document");
        auto* c = doc->createComment(data);
        return hostNodeValue(c);
    }, nullptr);
    g_commentClass.inherit(g_characterDataClass);

    // DocumentFragment
    g_documentFragmentClass.install("DocumentFragment", 0, [](Value, std::span<const Value>) -> Value {
        dom::Document* doc = currentHostDocument();
        if (!doc) return ev::throwTypeError("No active document");
        auto* f = doc->createDocumentFragment();
        return hostNodeValue(f);
    }, decorateFragmentProto);
    g_documentFragmentClass.inherit(g_nodeClass);

    // Document
    g_documentClass.install("Document", 0, documentConstructor, decorateDocumentProto);
    g_documentClass.inherit(g_nodeClass);
    g_htmlDocumentClass.install("HTMLDocument", 0, illegalConstructor, nullptr);
    g_htmlDocumentClass.inherit(g_documentClass);
    g_xmlDocumentClass.install("XMLDocument", 0, illegalConstructor, nullptr);
    g_xmlDocumentClass.inherit(g_documentClass);
    g_documentTypeClass.install("DocumentType", 0, illegalConstructor, decorateDocumentTypeProto);
    g_documentTypeClass.inherit(g_nodeClass);
    g_domImplementationClass.install("DOMImplementation", 0, illegalConstructor, nullptr);

    // ShadowRoot
    installShadowRootClass();

    // 2. Element
    g_elementClass.install("Element", 0, illegalConstructor, [](ObjectBuilder& b) {
        decorateElementProto(b);
        decorateAriaElements(b);
    });
    g_elementClass.inherit(g_nodeClass);
    installReflection("Element", g_elementClass.prototype());

    // 3. HTMLElement
    g_htmlElementClass.install("HTMLElement", 0, [](Value self_, std::span<const Value>) -> Value {
        return constructCustomElementBase(self_);
    }, decorateHtmlElementProto);
    g_htmlElementClass.inherit(g_elementClass);
    installReflection("HTMLElement", g_htmlElementClass.prototype());

    // 4. Per-tag interfaces extending HTMLElement
    struct TagClassInit {
        HostClass& cls;
        const char* name;
        void (*decorator)(ObjectBuilder&) = nullptr;
    };
    TagClassInit htmlTagClasses[] = {
        {g_htmlCanvasElementClass, "HTMLCanvasElement", decorateCanvasProto},
        {g_htmlDivElementClass, "HTMLDivElement"},
        {g_htmlInputElementClass, "HTMLInputElement", [](ObjectBuilder& b) {
             decorateInputProto(b);
             decorateListedProto(b);
             decorateTextSelection(b);
             decorateAttrElement(b, "popoverTargetElement", "popovertarget");
         }},
        {g_htmlSelectElementClass, "HTMLSelectElement", [](ObjectBuilder& b) {
             decorateSelectProto(b);
             decorateListedProto(b);
         }},
        {g_htmlTextAreaElementClass, "HTMLTextAreaElement", [](ObjectBuilder& b) {
             decorateTextareaProto(b);
             decorateListedProto(b);
             decorateTextSelection(b);
         }},
        {g_htmlButtonElementClass, "HTMLButtonElement", decorateButtonProto},
        {g_htmlScriptElementClass, "HTMLScriptElement", decorateScriptProto},
        {g_htmlStyleElementClass, "HTMLStyleElement"},
        {g_htmlAnchorElementClass, "HTMLAnchorElement", [](ObjectBuilder& b) {
             decorateHyperlinkProto(b);
             decorateAnchorText(b);
             decorateAttrElement(b, "interestForElement", "interestfor");
         }},
        {g_htmlAreaElementClass, "HTMLAreaElement", [](ObjectBuilder& b) {
             decorateHyperlinkProto(b);
             decorateAttrElement(b, "interestForElement", "interestfor");
         }},
        {g_htmlSpanElementClass, "HTMLSpanElement"},
        {g_htmlParagraphElementClass, "HTMLParagraphElement"},
        {g_htmlTableElementClass, "HTMLTableElement", decorateTableProto},
        {g_htmlTableRowElementClass, "HTMLTableRowElement", decorateTableRowProto},
        {g_htmlTableCellElementClass, "HTMLTableCellElement", decorateTableCellProto},
        {g_htmlUListElementClass, "HTMLUListElement"},
        {g_htmlLIElementClass, "HTMLLIElement"},
        {g_htmlFormElementClass, "HTMLFormElement", decorateFormProto},
        {g_htmlIFrameElementClass, "HTMLIFrameElement", decorateIFrameProto},
        {g_htmlAppViewElementClass, "HTMLAppViewElement", decorateAppViewProto},
        {g_htmlHeadingElementClass, "HTMLHeadingElement"},
        {g_htmlDetailsElementClass, "HTMLDetailsElement"},
        {g_htmlTemplateElementClass, "HTMLTemplateElement", decorateTemplateProto},
        {g_htmlDialogElementClass, "HTMLDialogElement", decorateDialogProto},
        {g_htmlTerminalElementClass, "HTMLTerminalElement", decorateTerminalProto},
        {g_htmlRemoteViewElementClass, "HTMLRemoteViewElement", applyRemoteViewDecorator},
        {g_htmlHtmlElementClass, "HTMLHtmlElement"},
        {g_htmlBodyElementClass, "HTMLBodyElement", decorateWindowReflectingProto},
    };

    for (auto& item : htmlTagClasses) {
        item.cls.install(item.name, 0, htmlConstructor, item.decorator);
        item.cls.inherit(g_htmlElementClass);
        installReflection(item.name, item.cls.prototype());
    }
    g_htmlScriptElementClass.setStatic("supports", ev::makeFunction(scriptSupports, 1, "supports"));
    // `Option` is HTMLOptionElement's legacy factory, the way `Image` is
    // HTMLImageElement's: one constructor under both names, so
    // `new Option() instanceof HTMLOptionElement` and `Option.prototype`
    // is the interface prototype.
    g_htmlOptionElementClass.install("HTMLOptionElement", 0, optionConstructor, [](ObjectBuilder& b) {
        decorateOptionProto(b);
        decorateFormOwner(b);
    });
    g_htmlOptionElementClass.alias("Option");
    g_htmlOptionElementClass.inherit(g_htmlElementClass);
    installReflection("HTMLOptionElement", g_htmlOptionElementClass.prototype());

    // 5. The media family is one level deeper: <video> and <audio> are
    // HTMLMediaElements, which is the interface a player library tests for
    // (`el instanceof HTMLMediaElement`) before it reads currentTime.
    // The playback surface (src, currentTime, play, readyState, ...) is
    // host_element_video.cpp; the video-only half (videoWidth, stepFrame,
    // frameRate) sits on HTMLVideoElement.
    g_htmlMediaElementClass.install("HTMLMediaElement", 0, illegalConstructor, [](ObjectBuilder& b) {
        decorateMediaProto(b);
        for (const auto& c : kMediaConstants) b.set(c.name, ev::fromDouble(c.val));
    });
    for (const auto& c : kMediaConstants) g_htmlMediaElementClass.setStatic(c.name, ev::fromDouble(c.val));
    g_htmlMediaElementClass.inherit(g_htmlElementClass);
    installReflection("HTMLMediaElement", g_htmlMediaElementClass.prototype());
    g_htmlVideoElementClass.install("HTMLVideoElement", 0, htmlConstructor, decorateVideoProto);
    g_htmlVideoElementClass.inherit(g_htmlMediaElementClass);
    installReflection("HTMLVideoElement", g_htmlVideoElementClass.prototype());
    // `Audio` is HTMLAudioElement's legacy factory, as `Option` above.
    g_htmlAudioElementClass.install("HTMLAudioElement", 0, audioConstructor, nullptr);
    g_htmlAudioElementClass.alias("Audio");
    g_htmlAudioElementClass.inherit(g_htmlMediaElementClass);

    // 6. The remaining per-tag brands, and the tag -> class map
    // elementInterfaceProto reads.
    g_extraTagByName = new std::unordered_map<std::string, const HostClass*>();
    for (size_t i = 0; i < sizeof(kExtraTags) / sizeof(kExtraTags[0]); ++i) {
        HostClass& cls = g_extraTagClasses[i];
        cls.install(kExtraTags[i].name, 0, htmlConstructor, kExtraTags[i].decorator);
        cls.inherit(g_htmlElementClass);
        installReflection(kExtraTags[i].name, cls.prototype());
        if (std::string_view(kExtraTags[i].name) == "HTMLUnknownElement") g_unknownElementClass = &cls;
        std::string tags = kExtraTags[i].tags;
        size_t start = 0;
        while (start < tags.size()) {
            size_t comma = tags.find(',', start);
            if (comma == std::string::npos) comma = tags.size();
            std::string tag = tags.substr(start, comma - start);
            if (!tag.empty()) (*g_extraTagByName)[tag] = &cls;
            start = comma + 1;
        }
    }
    for (const char* tag : kPlainTags) (*g_extraTagByName)[tag] = &g_htmlElementClass;

    // 7. Non-HTML namespaces
    installSvgInterfaces();
    g_mathMLElementClass.install("MathMLElement", 0, illegalConstructor, nullptr);
    g_mathMLElementClass.inherit(g_elementClass);
    installReflection("MathMLElement", g_mathMLElementClass.prototype());
    g_mathMLAnchorElementClass.install("MathMLAnchorElement", 0, illegalConstructor, decorateHyperlinkProto);
    g_mathMLAnchorElementClass.inherit(g_mathMLElementClass);
    installReflection("MathMLAnchorElement", g_mathMLAnchorElementClass.prototype());

    // 8. Platform brands
    installCanvas2DContextClass();
    g_dataTransferClass.install("DataTransfer", 0, illegalConstructor, nullptr);
    g_audioDestinationNodeClass.install("AudioDestinationNode", 0, illegalConstructor, nullptr);
    installPath2DClass();

    // 9. The list interfaces (NodeList, HTMLCollection and its HTML kinds).
    installDomListInterfaces();
    installOptionsCollectionMembers();
    installValidityStateClass();

    // 10. The form controls' own members, where a page looks for them. They
    // live on Element.prototype (a <div>'s `value` is an expando there), and
    // the controls' prototypes carry the same accessors as own properties, as
    // in a browser: React reads Object.getOwnPropertyDescriptor(
    // HTMLInputElement.prototype, 'value') to track an input's value and
    // calls its setter.
    const std::pair<const HostClass*, std::vector<const char*>> controls[] = {
        {&g_htmlInputElementClass, {"value", "checked"}},
        {&g_htmlTextAreaElementClass, {"value"}},
        {&g_htmlSelectElementClass, {"value", "selectedIndex"}},
        {&g_htmlButtonElementClass, {"value"}},
        {&g_htmlOptionElementClass, {"value"}},
    };
    for (const auto& [cls, names] : controls)
        for (const char* name : names) copyOwnProperty(g_elementClass.prototype(), cls->prototype(), name);
}

const HostClass& canvasRenderingContext2DHostClass() { return g_canvas2DContextClass; }
const HostClass& dataTransferHostClass() { return g_dataTransferClass; }

const HostClass& elementInterfaceClass(const dom::Element* el) {
    switch (el->ns()) {
        case dom::Element::Namespace::SVG: return svgInterfaceClass(el->tagName());
        case dom::Element::Namespace::MathML:
            return el->localName() == "a" ? g_mathMLAnchorElementClass : g_mathMLElementClass;
        case dom::Element::Namespace::HTML: break;
        default: return g_elementClass;
    }
    std::string tag = el->tagName();
    for (char& c : tag) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    if (tag == "canvas") return g_htmlCanvasElementClass;
    if (tag == "img") return htmlImageElementClass();
    if (tag == "div") return g_htmlDivElementClass;
    if (tag == "input") return g_htmlInputElementClass;
    if (tag == "select") return g_htmlSelectElementClass;
    if (tag == "textarea") return g_htmlTextAreaElementClass;
    if (tag == "button") return g_htmlButtonElementClass;
    if (tag == "script") return g_htmlScriptElementClass;
    if (tag == "style") return g_htmlStyleElementClass;
    if (tag == "a") return g_htmlAnchorElementClass;
    if (tag == "area") return g_htmlAreaElementClass;
    if (tag == "span") return g_htmlSpanElementClass;
    if (tag == "p") return g_htmlParagraphElementClass;
    if (tag == "table") return g_htmlTableElementClass;
    if (tag == "tr") return g_htmlTableRowElementClass;
    if (tag == "td" || tag == "th") return g_htmlTableCellElementClass;
    if (tag == "ul") return g_htmlUListElementClass;
    if (tag == "li") return g_htmlLIElementClass;
    if (tag == "form") return g_htmlFormElementClass;
    if (tag == "iframe") return g_htmlIFrameElementClass;
    if (tag == "appview") return g_htmlAppViewElementClass;
    if (tag == "h1" || tag == "h2" || tag == "h3" ||
        tag == "h4" || tag == "h5" || tag == "h6") {
        return g_htmlHeadingElementClass;
    }
    if (tag == "option") return g_htmlOptionElementClass;
    if (tag == "details") return g_htmlDetailsElementClass;
    if (tag == "template") return g_htmlTemplateElementClass;
    if (tag == "dialog") return g_htmlDialogElementClass;
    if (tag == "terminal") return g_htmlTerminalElementClass;
    if (tag == "remoteview") {
        ensurePackLoaded("remote", /*attachEngine=*/true);
        return g_htmlRemoteViewElementClass;
    }
    if (tag == "html") return g_htmlHtmlElementClass;
    if (tag == "body") return g_htmlBodyElementClass;
    if (tag == "video") return g_htmlVideoElementClass;
    if (tag == "audio") return g_htmlAudioElementClass;
    if (g_extraTagByName) {
        auto it = g_extraTagByName->find(tag);
        if (it != g_extraTagByName->end()) return *it->second;
    }
    // A name with a hyphen may be a custom element's, now or later.
    if (tag.find('-') != std::string::npos || tag.empty() || tag[0] == '#' || !g_unknownElementClass)
        return g_htmlElementClass;
    return *g_unknownElementClass;
}

Value elementInterfaceProto(const dom::Element* el) {
    return elementInterfaceClass(el).prototype();
}

void setRemoteViewProtoDecorator(void (*decorator)(ObjectBuilder&)) {
    auto& st = htmlInterfaceState();
    st.remoteViewProtoDecorator = decorator;
    ev::Realm* realm = ev::currentRealm();
    if (!decorator || st.remoteViewDecoratedRealms.count(realm)) return;
    Value proto = g_htmlRemoteViewElementClass.prototype();
    if (ev::isObject(proto)) {
        ObjectBuilder b(proto);
        decorator(b);
        st.remoteViewDecoratedRealms.insert(realm);
    }
}

}  // namespace bro::bronze_host
