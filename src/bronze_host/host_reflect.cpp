// The reflection table: every IDL attribute that only reads and writes a
// content attribute, one row each, and the one getter and setter they share.
// Attributes that do more (an image's src, a control's value, `open` of a
// dialog) are their interface's own decorator's and have no row here.

#include "bronze_host/host_reflect.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_trusted_types.h"
#include "bronze_host/host_url_reflect.h"
#include "bronze_host/host_values.h"

#include "dom/document.h"
#include "dom/element.h"

#include <cmath>
#include <cstdlib>

namespace bro::bronze_host {

namespace {

enum class Kind : uint8_t {
    String,
    StringNullEmpty,  // [LegacyNullToEmptyString]
    StringNullable,   // null without the attribute; null removes it
    Url,
    Action,           // a URL whose absence, or "", is the document's
    Enum,
    EnumNullable,
    Boolean,
    Long,
    NonNegative,      // long, limited to non-negative
    Unsigned,
    Positive,         // unsigned long, limited to positive
    PositiveFallback, // the same, where zero writes the default
    Clamped,
    Double,
    PositiveDouble,
    Tokens,           // [PutForwards=value]
};

// An enumerated attribute's states. `missing` and `invalid` are what it reads
// as without the attribute and with a value that is none of `words`; `empty`
// is what "" reads as where that is not `invalid`.
struct EnumDef {
    const char* const* words;
    size_t count;
    const char* missing;
    const char* invalid;
    const char* empty = nullptr;
};

struct Row {
    const char* idl;
    const char* attr;
    Kind kind;
    const EnumDef* states = nullptr;
    double def = 0;
    double min = 0;
    double max = 0;
};

template <size_t N>
constexpr EnumDef states(const char* const (&words)[N], const char* missing, const char* invalid,
                         const char* empty = nullptr) {
    return {words, N, missing, invalid, empty};
}

constexpr const char* kDirWords[] = {"ltr", "rtl", "auto"};
constexpr const char* kInputModeWords[] = {"none", "text", "tel", "url", "email", "numeric", "decimal", "search"};
constexpr const char* kEnterKeyWords[] = {"enter", "done", "go", "next", "previous", "search", "send"};
constexpr const char* kCapitalizeWords[] = {"off", "none", "on", "sentences", "words", "characters"};
constexpr const char* kCorsWords[] = {"anonymous", "use-credentials"};
constexpr const char* kReferrerWords[] = {"no-referrer", "no-referrer-when-downgrade", "same-origin", "origin",
                                          "strict-origin", "origin-when-cross-origin",
                                          "strict-origin-when-cross-origin", "unsafe-url"};
constexpr const char* kPriorityWords[] = {"high", "low", "auto"};
constexpr const char* kLoadingWords[] = {"lazy", "eager"};
constexpr const char* kDecodingWords[] = {"async", "sync", "auto"};
constexpr const char* kPreloadWords[] = {"none", "metadata", "auto"};
constexpr const char* kAsWords[] = {"fetch", "audio", "document", "embed", "font", "image", "manifest", "object",
                                    "report", "script", "sharedworker", "style", "track", "video", "worker", "xslt"};
constexpr const char* kTrackWords[] = {"subtitles", "captions", "descriptions", "chapters", "metadata"};
constexpr const char* kOnOffWords[] = {"on", "off"};
constexpr const char* kEnctypeWords[] = {"application/x-www-form-urlencoded", "multipart/form-data", "text/plain"};
constexpr const char* kMethodWords[] = {"get", "post", "dialog"};
constexpr const char* kInputTypeWords[] = {"hidden", "text", "search", "tel", "url", "email", "password", "date",
                                           "month", "week", "time", "datetime-local", "number", "range", "color",
                                           "checkbox", "radio", "file", "submit", "image", "reset", "button"};
constexpr const char* kColorSpaceWords[] = {"limited-srgb", "display-p3"};
constexpr const char* kPopoverActionWords[] = {"toggle", "show", "hide"};
constexpr const char* kScopeWords[] = {"row", "col", "rowgroup", "colgroup"};
constexpr const char* kBehaviorWords[] = {"scroll", "slide", "alternate"};
constexpr const char* kDirectionWords[] = {"up", "right", "down", "left"};
constexpr const char* kShadowModeWords[] = {"open", "closed"};
constexpr const char* kSlotAssignmentWords[] = {"named", "manual"};
constexpr const char* kClosedByWords[] = {"any", "closerequest", "none"};

constexpr EnumDef kDir = states(kDirWords, "", "");
constexpr EnumDef kInputMode = states(kInputModeWords, "", "");
constexpr EnumDef kEnterKey = states(kEnterKeyWords, "", "");
constexpr EnumDef kCors = states(kCorsWords, nullptr, "anonymous");
constexpr EnumDef kReferrer = states(kReferrerWords, "", "");
constexpr EnumDef kPriority = states(kPriorityWords, "auto", "auto");
constexpr EnumDef kLoading = states(kLoadingWords, "eager", "eager");
constexpr EnumDef kDecoding = states(kDecodingWords, "auto", "auto");
constexpr EnumDef kPreload = states(kPreloadWords, "metadata", "metadata", "auto");
constexpr EnumDef kAs = states(kAsWords, "", "");
constexpr EnumDef kTrack = states(kTrackWords, "subtitles", "metadata");
constexpr EnumDef kOnOff = states(kOnOffWords, "on", "on");
constexpr EnumDef kEnctype = states(kEnctypeWords, "application/x-www-form-urlencoded", "application/x-www-form-urlencoded");
constexpr EnumDef kFormEnctype = states(kEnctypeWords, "", "application/x-www-form-urlencoded");
constexpr EnumDef kMethod = states(kMethodWords, "get", "get");
constexpr EnumDef kFormMethod = states(kMethodWords, "", "get");
constexpr EnumDef kInputType = states(kInputTypeWords, "text", "text");
constexpr EnumDef kColorSpace = states(kColorSpaceWords, "limited-srgb", "limited-srgb");
constexpr EnumDef kPopoverAction = states(kPopoverActionWords, "toggle", "toggle");
constexpr EnumDef kScope = states(kScopeWords, "", "");
constexpr EnumDef kBehavior = states(kBehaviorWords, "scroll", "scroll");
constexpr EnumDef kDirection = states(kDirectionWords, "left", "left");
constexpr EnumDef kShadowMode = states(kShadowModeWords, "", "");
constexpr EnumDef kSlotAssignment = states(kSlotAssignmentWords, "named", "named");
constexpr EnumDef kClosedBy = states(kClosedByWords, "", "");
constexpr EnumDef kCapitalize = states(kCapitalizeWords, "", "sentences", "");

constexpr Row S(const char* idl, const char* attr) { return {idl, attr, Kind::String}; }
constexpr Row S(const char* name) { return S(name, name); }
constexpr Row N(const char* idl, const char* attr) { return {idl, attr, Kind::StringNullEmpty}; }
constexpr Row Q(const char* idl, const char* attr) { return {idl, attr, Kind::StringNullable}; }
constexpr Row U(const char* idl, const char* attr) { return {idl, attr, Kind::Url}; }
constexpr Row B(const char* idl, const char* attr) { return {idl, attr, Kind::Boolean}; }
constexpr Row B(const char* name) { return B(name, name); }
constexpr Row E(const char* idl, const char* attr, const EnumDef& e) { return {idl, attr, Kind::Enum, &e}; }
constexpr Row T(const char* idl, const char* attr) { return {idl, attr, Kind::Tokens}; }
constexpr Row Num(const char* idl, const char* attr, Kind kind, double def = 0, double min = 0, double max = 0) {
    return {idl, attr, kind, nullptr, def, min, max};
}
constexpr Row kCrossOrigin{"crossOrigin", "crossorigin", Kind::EnumNullable, &kCors};
constexpr Row kReferrerPolicy = E("referrerPolicy", "referrerpolicy", kReferrer);
constexpr Row kFetchPriority = E("fetchPriority", "fetchpriority", kPriority);

constexpr Row kElement[] = {
    Q("role", "role"),
    Q("ariaAtomic", "aria-atomic"), Q("ariaAutoComplete", "aria-autocomplete"),
    Q("ariaBrailleLabel", "aria-braillelabel"), Q("ariaBrailleRoleDescription", "aria-brailleroledescription"),
    Q("ariaBusy", "aria-busy"), Q("ariaChecked", "aria-checked"), Q("ariaColCount", "aria-colcount"),
    Q("ariaColIndex", "aria-colindex"), Q("ariaColIndexText", "aria-colindextext"), Q("ariaColSpan", "aria-colspan"),
    Q("ariaCurrent", "aria-current"), Q("ariaDescription", "aria-description"), Q("ariaDisabled", "aria-disabled"),
    Q("ariaExpanded", "aria-expanded"), Q("ariaHasPopup", "aria-haspopup"), Q("ariaHidden", "aria-hidden"),
    Q("ariaInvalid", "aria-invalid"), Q("ariaKeyShortcuts", "aria-keyshortcuts"), Q("ariaLabel", "aria-label"),
    Q("ariaLevel", "aria-level"), Q("ariaLive", "aria-live"), Q("ariaModal", "aria-modal"),
    Q("ariaMultiLine", "aria-multiline"), Q("ariaMultiSelectable", "aria-multiselectable"),
    Q("ariaOrientation", "aria-orientation"), Q("ariaPlaceholder", "aria-placeholder"),
    Q("ariaPosInSet", "aria-posinset"), Q("ariaPressed", "aria-pressed"), Q("ariaReadOnly", "aria-readonly"),
    Q("ariaRelevant", "aria-relevant"), Q("ariaRequired", "aria-required"),
    Q("ariaRoleDescription", "aria-roledescription"), Q("ariaRowCount", "aria-rowcount"),
    Q("ariaRowIndex", "aria-rowindex"), Q("ariaRowIndexText", "aria-rowindextext"), Q("ariaRowSpan", "aria-rowspan"),
    Q("ariaSelected", "aria-selected"), Q("ariaSetSize", "aria-setsize"), Q("ariaSort", "aria-sort"),
    Q("ariaValueMax", "aria-valuemax"), Q("ariaValueMin", "aria-valuemin"), Q("ariaValueNow", "aria-valuenow"),
    Q("ariaValueText", "aria-valuetext"),
    S("slot"),
};
constexpr Row kHtmlElement[] = {
    S("title"), S("lang"), E("dir", "dir", kDir), S("accessKey", "accesskey"), B("autofocus"), B("inert"),
    E("inputMode", "inputmode", kInputMode), E("enterKeyHint", "enterkeyhint", kEnterKey),
    E("autocapitalize", "autocapitalize", kCapitalize),
};
constexpr Row kSvgElement[] = {B("autofocus")};
constexpr Row kSvgAnchor[] = {S("download"), S("ping"), S("rel"), T("relList", "rel"), S("hreflang"), S("type"), kReferrerPolicy};
constexpr Row kSvgScript[] = {S("type"), B("async"), B("defer"), kCrossOrigin, kReferrerPolicy};
constexpr Row kSvgStyle[] = {S("type"), S("media"), S("title")};
constexpr Row kSvgImage[] = {kReferrerPolicy, kFetchPriority, kCrossOrigin};

constexpr Row kAlign[] = {S("align")};
constexpr Row kCompact[] = {B("compact")};
constexpr Row kName[] = {S("name")};
constexpr Row kHtml[] = {S("version")};
constexpr Row kBody[] = {N("text", "text"), N("link", "link"), N("vLink", "vlink"), N("aLink", "alink"),
                         N("bgColor", "bgcolor"), S("background")};
constexpr Row kBase[] = {U("href", "href"), S("target")};
constexpr Row kLink[] = {
    U("href", "href"), kCrossOrigin, S("rel"), T("relList", "rel"), E("as", "as", kAs), S("media"), S("integrity"),
    S("hreflang"), S("type"), T("sizes", "sizes"), S("imageSrcset", "imagesrcset"), S("imageSizes", "imagesizes"),
    kReferrerPolicy, kFetchPriority, T("blocking", "blocking"), S("charset"), S("rev"), S("target"),
    B("disabled"),
};
constexpr Row kMeta[] = {S("name"), S("httpEquiv", "http-equiv"), S("content"), S("media"), S("scheme")};
constexpr Row kStyle[] = {S("media"), S("type"), T("blocking", "blocking")};
constexpr Row kScript[] = {
    U("src", "src"), S("type"), B("noModule", "nomodule"), S("charset"), B("defer"), kCrossOrigin, S("integrity"),
    kReferrerPolicy, kFetchPriority, T("blocking", "blocking"), S("event"), S("htmlFor", "for"),
};
constexpr Row kTemplate[] = {
    E("shadowRootMode", "shadowrootmode", kShadowMode),
    B("shadowRootDelegatesFocus", "shadowrootdelegatesfocus"), B("shadowRootClonable", "shadowrootclonable"),
    B("shadowRootSerializable", "shadowrootserializable"),
    E("shadowRootSlotAssignment", "shadowrootslotassignment", kSlotAssignment),
    S("shadowRootCustomElementRegistry", "shadowrootcustomelementregistry"),
};
constexpr Row kHr[] = {S("align"), S("color"), B("noShade", "noshade"), S("size"), S("width")};
constexpr Row kPre[] = {Num("width", "width", Kind::Long)};
constexpr Row kQuote[] = {U("cite", "cite")};
constexpr Row kMod[] = {U("cite", "cite"), S("dateTime", "datetime")};
constexpr Row kOl[] = {B("reversed"), Num("start", "start", Kind::Long, 1), S("type"), B("compact")};
constexpr Row kUl[] = {B("compact"), S("type")};
constexpr Row kLi[] = {Num("value", "value", Kind::Long), S("type")};
constexpr Row kAnchor[] = {
    U("href", "href"), S("target"), S("download"), S("ping"), S("rel"), T("relList", "rel"), S("hreflang"), S("type"),
    kReferrerPolicy, S("coords"), S("charset"), S("name"), S("rev"), S("shape"),
};
constexpr Row kArea[] = {
    U("href", "href"), S("alt"), S("coords"), S("shape"), S("target"), S("download"), S("ping"), S("rel"),
    T("relList", "rel"), kReferrerPolicy, S("hreflang"), S("type"), B("noHref", "nohref"),
};
constexpr Row kData[] = {S("value")};
constexpr Row kTime[] = {S("dateTime", "datetime")};
constexpr Row kBr[] = {S("clear")};
constexpr Row kImage[] = {
    S("alt"), S("srcset"), S("sizes"), kCrossOrigin, S("useMap", "usemap"), B("isMap", "ismap"), kReferrerPolicy,
    E("decoding", "decoding", kDecoding), E("loading", "loading", kLoading), kFetchPriority, S("name"),
    U("lowsrc", "lowsrc"), S("align"), Num("hspace", "hspace", Kind::Unsigned), Num("vspace", "vspace", Kind::Unsigned),
    U("longDesc", "longdesc"), N("border", "border"),
};
constexpr Row kIframe[] = {
    S("srcdoc"), S("name"), T("sandbox", "sandbox"), S("allow"), B("allowFullscreen", "allowfullscreen"), S("width"),
    S("height"), kReferrerPolicy, E("loading", "loading", kLoading), S("align"), S("scrolling"),
    S("frameBorder", "frameborder"), U("longDesc", "longdesc"), N("marginHeight", "marginheight"),
    N("marginWidth", "marginwidth"),
};
constexpr Row kAppView[] = {S("name"), S("width"), S("height")};
constexpr Row kEmbed[] = {U("src", "src"), S("type"), S("width"), S("height"), S("align"), S("name")};
constexpr Row kObject[] = {
    U("data", "data"), S("type"), S("name"), S("useMap", "usemap"), S("width"), S("height"), S("align"), S("archive"),
    S("code"), B("declare"), Num("hspace", "hspace", Kind::Unsigned), S("standby"),
    Num("vspace", "vspace", Kind::Unsigned), U("codeBase", "codebase"), S("codeType", "codetype"), N("border", "border"),
};
constexpr Row kParam[] = {S("name"), S("value"), S("type"), S("valueType", "valuetype")};
constexpr Row kMedia[] = {
    kCrossOrigin, E("preload", "preload", kPreload), B("autoplay"), B("controls"), T("controlsList", "controlslist"),
    B("defaultMuted", "muted"), E("loading", "loading", kLoading),
};
constexpr Row kVideo[] = {
    Num("width", "width", Kind::Unsigned), Num("height", "height", Kind::Unsigned), U("poster", "poster"),
    B("playsInline", "playsinline"),
};
constexpr Row kSource[] = {U("src", "src"), S("type"), S("srcset"), S("sizes"), S("media"),
                           Num("width", "width", Kind::Unsigned), Num("height", "height", Kind::Unsigned)};
constexpr Row kTrackRows[] = {E("kind", "kind", kTrack), U("src", "src"), S("srclang"), S("label"), B("default")};
constexpr Row kForm[] = {
    S("acceptCharset", "accept-charset"), {"action", "action", Kind::Action}, E("autocomplete", "autocomplete", kOnOff),
    E("enctype", "enctype", kEnctype), E("encoding", "enctype", kEnctype), E("method", "method", kMethod), S("name"),
    B("noValidate", "novalidate"), S("target"), S("rel"), T("relList", "rel"),
};
constexpr Row kFieldset[] = {B("disabled"), S("name")};
constexpr Row kLabel[] = {S("htmlFor", "for")};
constexpr Row kInput[] = {
    S("accept"), B("alpha"), S("alt"), S("autocomplete"), E("colorSpace", "colorspace", kColorSpace),
    B("defaultChecked", "checked"), S("dirName", "dirname"), B("disabled"),
    {"formAction", "formaction", Kind::Action}, E("formEnctype", "formenctype", kFormEnctype),
    E("formMethod", "formmethod", kFormMethod), B("formNoValidate", "formnovalidate"), S("formTarget", "formtarget"),
    S("max"), Num("maxLength", "maxlength", Kind::NonNegative, -1), S("min"),
    Num("minLength", "minlength", Kind::NonNegative, -1), B("multiple"), S("name"), S("pattern"), S("placeholder"),
    B("readOnly", "readonly"), B("required"), Num("size", "size", Kind::Positive, 20), U("src", "src"), S("step"),
    B("switch"), E("type", "type", kInputType), S("defaultValue", "value"),
    S("align"), S("useMap", "usemap"), S("capture"), B("webkitdirectory"),
    E("popoverTargetAction", "popovertargetaction", kPopoverAction),
};
constexpr Row kButton[] = {
    B("disabled"), {"formAction", "formaction", Kind::Action}, E("formEnctype", "formenctype", kFormEnctype),
    E("formMethod", "formmethod", kFormMethod), B("formNoValidate", "formnovalidate"), S("formTarget", "formtarget"),
    S("name"), E("popoverTargetAction", "popovertargetaction", kPopoverAction),
};
constexpr Row kSelect[] = {S("autocomplete"), B("disabled"), B("multiple"), S("name"), B("required"),
                           Num("size", "size", Kind::Unsigned)};
constexpr Row kOptgroup[] = {B("disabled"), S("label")};
constexpr Row kOption[] = {B("disabled"), B("defaultSelected", "selected")};
constexpr Row kTextarea[] = {
    S("autocomplete"), Num("cols", "cols", Kind::PositiveFallback, 20), S("dirName", "dirname"), B("disabled"),
    Num("maxLength", "maxlength", Kind::NonNegative, -1), Num("minLength", "minlength", Kind::NonNegative, -1),
    S("name"), S("placeholder"), B("readOnly", "readonly"), B("required"),
    Num("rows", "rows", Kind::PositiveFallback, 2), S("wrap"),
};
constexpr Row kOutput[] = {T("htmlFor", "for"), S("name")};
constexpr Row kProgress[] = {Num("max", "max", Kind::PositiveDouble, 1)};
constexpr Row kDetails[] = {S("name"), B("open")};
constexpr Row kDialog[] = {E("closedBy", "closedby", kClosedBy)};
constexpr Row kTable[] = {
    S("align"), S("border"), S("frame"), S("rules"), S("summary"), S("width"), N("bgColor", "bgcolor"),
    N("cellPadding", "cellpadding"), N("cellSpacing", "cellspacing"),
};
constexpr Row kCol[] = {Num("span", "span", Kind::Clamped, 1, 1, 1000), S("align"), S("ch", "char"),
                        S("chOff", "charoff"), S("vAlign", "valign"), S("width")};
constexpr Row kSection[] = {S("align"), S("ch", "char"), S("chOff", "charoff"), S("vAlign", "valign")};
constexpr Row kTableRow[] = {S("align"), S("ch", "char"), S("chOff", "charoff"), S("vAlign", "valign"),
                             N("bgColor", "bgcolor")};
constexpr Row kCell[] = {
    Num("colSpan", "colspan", Kind::Clamped, 1, 1, 1000), Num("rowSpan", "rowspan", Kind::Clamped, 1, 0, 65534),
    S("headers"), E("scope", "scope", kScope), S("abbr"), S("align"), S("axis"), S("height"), S("width"),
    S("ch", "char"), S("chOff", "charoff"), B("noWrap", "nowrap"), S("vAlign", "valign"), N("bgColor", "bgcolor"),
};
constexpr Row kMarquee[] = {
    E("behavior", "behavior", kBehavior), S("bgColor", "bgcolor"), E("direction", "direction", kDirection), S("height"),
    Num("hspace", "hspace", Kind::Unsigned), Num("scrollAmount", "scrollamount", Kind::Unsigned, 6),
    Num("scrollDelay", "scrolldelay", Kind::Unsigned, 85), B("trueSpeed", "truespeed"),
    Num("vspace", "vspace", Kind::Unsigned), S("width"),
};
constexpr Row kFrameset[] = {S("cols"), S("rows")};
constexpr Row kFrame[] = {
    S("name"), S("scrolling"), U("src", "src"), S("frameBorder", "frameborder"), U("longDesc", "longdesc"),
    B("noResize", "noresize"), N("marginHeight", "marginheight"), N("marginWidth", "marginwidth"),
};
constexpr Row kFont[] = {N("color", "color"), S("face"), S("size")};

struct Group {
    std::string_view name;
    const Row* rows;
    size_t count;
};
template <size_t Count>
constexpr Group group(std::string_view name, const Row (&rows)[Count]) {
    return {name, rows, Count};
}

constexpr Group kGroups[] = {
    group("Element", kElement), group("HTMLElement", kHtmlElement), group("SVGElement", kSvgElement),
    group("SVGAElement", kSvgAnchor), group("SVGScriptElement", kSvgScript), group("SVGStyleElement", kSvgStyle),
    group("SVGImageElement", kSvgImage),
    group("MathMLElement", kSvgElement), group("MathMLAnchorElement", kAnchor),
    group("HTMLHtmlElement", kHtml), group("HTMLBodyElement", kBody), group("HTMLBaseElement", kBase),
    group("HTMLLinkElement", kLink), group("HTMLMetaElement", kMeta), group("HTMLStyleElement", kStyle),
    group("HTMLScriptElement", kScript), group("HTMLTemplateElement", kTemplate), group("HTMLSlotElement", kName),
    group("HTMLHeadingElement", kAlign), group("HTMLParagraphElement", kAlign), group("HTMLDivElement", kAlign),
    group("HTMLLegendElement", kAlign), group("HTMLTableCaptionElement", kAlign), group("HTMLHRElement", kHr),
    group("HTMLPreElement", kPre), group("HTMLQuoteElement", kQuote), group("HTMLModElement", kMod),
    group("HTMLOListElement", kOl), group("HTMLUListElement", kUl), group("HTMLLIElement", kLi),
    group("HTMLDListElement", kCompact), group("HTMLMenuElement", kCompact), group("HTMLDirectoryElement", kCompact),
    group("HTMLAnchorElement", kAnchor), group("HTMLAreaElement", kArea), group("HTMLDataElement", kData),
    group("HTMLTimeElement", kTime), group("HTMLBRElement", kBr), group("HTMLImageElement", kImage),
    group("HTMLIFrameElement", kIframe), group("HTMLAppViewElement", kAppView), group("HTMLEmbedElement", kEmbed), group("HTMLObjectElement", kObject),
    group("HTMLParamElement", kParam), group("HTMLMediaElement", kMedia), group("HTMLVideoElement", kVideo),
    group("HTMLSourceElement", kSource), group("HTMLTrackElement", kTrackRows), group("HTMLMapElement", kName),
    group("HTMLFormElement", kForm), group("HTMLFieldSetElement", kFieldset), group("HTMLLabelElement", kLabel),
    group("HTMLInputElement", kInput), group("HTMLButtonElement", kButton), group("HTMLSelectElement", kSelect),
    group("HTMLOptGroupElement", kOptgroup), group("HTMLOptionElement", kOption),
    group("HTMLTextAreaElement", kTextarea), group("HTMLOutputElement", kOutput),
    group("HTMLProgressElement", kProgress), group("HTMLDetailsElement", kDetails), group("HTMLDialogElement", kDialog),
    group("HTMLTableElement", kTable), group("HTMLTableColElement", kCol), group("HTMLTableSectionElement", kSection),
    group("HTMLTableRowElement", kTableRow), group("HTMLTableCellElement", kCell), group("HTMLMarqueeElement", kMarquee),
    group("HTMLFrameSetElement", kFrameset), group("HTMLFrameElement", kFrame), group("HTMLFontElement", kFont),
};

// ---- reading ---------------------------------------------------------------

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }

bool sameWord(const std::string& value, const char* word) {
    size_t i = 0;
    for (; i < value.size() && word[i]; ++i) {
        char c = value[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != word[i]) return false;
    }
    return i == value.size() && !word[i];
}

// "Rules for parsing integers". A value past any IDL type's range is left
// past it.
bool parseInteger(const std::string& s, double& out) {
    size_t i = 0;
    while (i < s.size() && isSpace(s[i])) ++i;
    bool negative = false;
    if (i < s.size() && (s[i] == '-' || s[i] == '+')) negative = s[i++] == '-';
    if (i >= s.size() || !isDigit(s[i])) return false;
    double v = 0;
    for (; i < s.size() && isDigit(s[i]); ++i) v = v * 10 + (s[i] - '0');
    out = v == 0 ? 0 : negative ? -v : v;
    return true;
}

// "Rules for parsing floating-point number values".
bool parseDouble(const std::string& s, double& out) {
    size_t i = 0;
    while (i < s.size() && isSpace(s[i])) ++i;
    if (i < s.size() && s[i] == '+') ++i;
    const size_t start = i;
    if (i < s.size() && s[i] == '-') {
        if (i > 0 && s[i - 1] == '+') return false;
        ++i;
    }
    const bool fraction = i + 1 < s.size() && s[i] == '.' && isDigit(s[i + 1]);
    if (!fraction && (i >= s.size() || !isDigit(s[i]))) return false;
    while (i < s.size() && isDigit(s[i])) ++i;
    if (i < s.size() && s[i] == '.') {
        ++i;
        while (i < s.size() && isDigit(s[i])) ++i;
    }
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        size_t j = i + 1;
        if (j < s.size() && (s[j] == '-' || s[j] == '+')) ++j;
        if (j < s.size() && isDigit(s[j])) {
            while (j < s.size() && isDigit(s[j])) ++j;
            i = j;
        }
    }
    const double v = std::strtod(s.substr(start, i - start).c_str(), nullptr);
    if (!std::isfinite(v)) return false;
    out = v == 0 ? 0 : v;
    return true;
}

constexpr double kMaxLong = 2147483647.0;
constexpr double kMinLong = -2147483648.0;

double readNumber(const Row& r, const dom::Element* el) {
    if (!el->hasAttribute(r.attr)) return r.def;
    const std::string& text = el->getAttribute(r.attr);
    double v = 0;
    if (r.kind == Kind::Double || r.kind == Kind::PositiveDouble) {
        return parseDouble(text, v) && (r.kind == Kind::Double || v > 0) ? v : r.def;
    }
    if (!parseInteger(text, v)) return r.def;
    switch (r.kind) {
        case Kind::Long: return v >= kMinLong && v <= kMaxLong ? v : r.def;
        case Kind::Positive:
        case Kind::PositiveFallback: return v >= 1 && v <= kMaxLong ? v : r.def;
        case Kind::Clamped: return v < 0 ? r.def : v < r.min ? r.min : v > r.max ? r.max : v;
        default: return v >= 0 && v <= kMaxLong ? v : r.def;
    }
}

const char* readEnum(const Row& r, const dom::Element* el) {
    const EnumDef& e = *r.states;
    if (!el->hasAttribute(r.attr)) return e.missing;
    const std::string& v = el->getAttribute(r.attr);
    if (v.empty()) return e.empty ? e.empty : e.invalid;
    for (size_t i = 0; i < e.count; ++i)
        if (sameWord(v, e.words[i])) return e.words[i];
    return e.invalid;
}

Value readRow(const Row& r, HostNodeState* st) {
    const dom::Element* el = st->el;
    switch (r.kind) {
        case Kind::String:
        case Kind::StringNullEmpty: return ev::fromUtf8(el->getAttribute(r.attr));
        case Kind::StringNullable:
            return el->hasAttribute(r.attr) ? ev::fromUtf8(el->getAttribute(r.attr)) : ev::null();
        case Kind::Url: return ev::fromUtf8(reflectedUrl(el, r.attr));
        case Kind::Action:
            return ev::fromUtf8(el->getAttribute(r.attr).empty() ? documentUrl(el->document()) : reflectedUrl(el, r.attr));
        case Kind::Enum:
        case Kind::EnumNullable: {
            const char* v = readEnum(r, el);
            return v ? ev::fromUtf8(v) : ev::null();
        }
        case Kind::Boolean: return ev::fromBool(el->hasAttribute(r.attr));
        case Kind::Tokens: return reflectedTokenList(st, r.attr);
        default: return ev::fromDouble(readNumber(r, el));
    }
}

// ---- writing ---------------------------------------------------------------

std::string integerText(double v) { return std::to_string(static_cast<long long>(v)); }

Value indexSize(const Row& r) {
    return ev::throwValue(hostMakeDomError("IndexSizeError", std::string(r.idl) + ": the value is out of range"));
}

// The attribute's new text; false to leave the attribute as it is.
bool numberText(const Row& r, Value v, std::string& out) {
    const double d = hostNumber(v);
    switch (r.kind) {
        case Kind::Long: out = integerText(jsToInt32(d)); return true;
        case Kind::NonNegative: {
            const int32_t n = jsToInt32(d);
            if (n < 0) indexSize(r);
            out = integerText(n);
            return true;
        }
        case Kind::Double:
        case Kind::PositiveDouble:
            if (!std::isfinite(d)) ev::throwTypeError(std::string(r.idl) + ": the value is not a finite number");
            if (r.kind == Kind::PositiveDouble && !(d > 0)) return false;
            out = ev::toUtf8(ev::fromDouble(d == 0 ? 0.0 : d));
            return true;
        default: {
            double n = jsToUint32(d);
            if (r.kind == Kind::Positive && n == 0) indexSize(r);
            if (n > kMaxLong || (r.kind == Kind::PositiveFallback && n == 0)) n = r.def;
            out = integerText(n);
            return true;
        }
    }
}

Value writeRow(const Row& r, Value self, Value v) {
    const ev::Persistent receiver(self);
    HostNodeState* st = hostNodeStateOfValue(self);
    if (!st || !st->el) return ev::undefined();
    std::string text;
    bool remove = false;
    switch (r.kind) {
        case Kind::Boolean:
            remove = !ev::toBool(v);
            break;
        case Kind::StringNullable:
        case Kind::EnumNullable:
            remove = ev::isNull(v) || ev::isUndefined(v);
            if (!remove) text = hostDomString(v);
            break;
        case Kind::StringNullEmpty:
            if (!ev::isNull(v)) text = hostDomString(v);
            break;
        case Kind::String:
        case Kind::Url:
        case Kind::Action:
            // A script's src, an iframe's srcdoc and their like are sinks.
            text = trustedAttributeText(st->el, r.attr, v);
            break;
        case Kind::Enum:
        case Kind::Tokens:
            text = hostDomString(v);
            break;
        default:
            if (!numberText(r, v, text)) return ev::undefined();
            break;
    }
    // The conversion may have run the value's toString().
    st = hostNodeStateOfValue(receiver.get());
    if (!st || !st->el) return ev::undefined();
    if (!remove) {
        if (r.kind == Kind::Boolean && st->el->hasAttribute(r.attr)) return ev::undefined();
        writeReflected(st->el, r.attr, text);
    } else {
        removeReflected(st->el, r.attr);
    }
    return ev::undefined();
}

}  // namespace

double hostNumber(Value v) {
    if (v.isNumber()) return v.asNumber();
    if (!ev::isObject(v) && !ev::isFunction(v) && !ev::isSymbol(v)) return ev::toDouble(v);
    const ev::Persistent arg(v);
    const ev::Persistent ctor(ev::globalValue("Number").value);
    const Value args[1] = {arg.get()};
    ev::CallResult r = ev::call(ctor.get(), ev::undefined(), std::span<const Value>(args, 1));
    if (r.thrown) ev::throwValue(r.value);
    return ev::toDouble(r.value);
}

bool attributeNumber(const dom::Element* el, const char* attr, double& out) {
    return el->hasAttribute(attr) && parseDouble(el->getAttribute(attr), out);
}

void writeReflected(dom::Element* el, const std::string& name, const std::string& value) {
    const bool had = el->hasAttribute(name);
    const std::string old = had ? el->getAttribute(name) : std::string();
    el->setAttribute(name, value);
    onCustomElementAttributeChanged(el, name, had ? old.c_str() : nullptr, value.c_str());
}

void removeReflected(dom::Element* el, const std::string& name) {
    if (!el->hasAttribute(name)) return;
    const std::string old = el->getAttribute(name);
    el->removeAttribute(name);
    onCustomElementAttributeChanged(el, name, old.c_str(), nullptr);
}

void installReflection(std::string_view interfaceName, Value proto) {
    for (const Group& g : kGroups) {
        if (g.name != interfaceName) continue;
        ObjectBuilder b(proto);
        for (size_t i = 0; i < g.count; ++i) {
            const Row* row = &g.rows[i];
            b.accessor(
                row->idl,
                [row](Value self, std::span<const Value>) -> Value {
                    HostNodeState* st = hostNodeStateOfValue(self);
                    return st && st->el ? readRow(*row, st) : ev::undefined();
                },
                [row](Value self, std::span<const Value> a) -> Value { return writeRow(*row, self, argAt(a, 0)); });
        }
        return;
    }
}

}  // namespace bro::bronze_host
