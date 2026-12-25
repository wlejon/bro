// What HTMLElement has beyond the attributes host_reflect.cpp reflects
// (hidden, draggable, translate, spellcheck, contentEditable, nonce), and the
// small members of single interfaces: title.text, a.text, script.text and
// async, option's text / label / index, progress and meter.

#include "bronze_host/host_html_globals.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_inner_text.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_reflect.h"
#include "bronze_host/host_trusted_types.h"
#include "bronze_host/host_values.h"

#include "dom/control_state.h"
#include "dom/element.h"
#include "dom/text_node.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

using Get = std::function<Value(dom::Element*)>;
using Set = std::function<void(dom::Element*, Value)>;

// An accessor over the receiver's element. The setter converts its value
// itself, and before it looks at the element: a toString() may run script.
void define(ObjectBuilder& b, const char* name, Get get, Set set = nullptr) {
    const auto getter = [get](Value self, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self);
        return st && st->el ? get(st->el) : ev::undefined();
    };
    if (!set) {
        b.accessor(name, getter, nullptr);
        return;
    }
    b.accessor(name, getter, [set](Value self, std::span<const Value> a) -> Value {
        const ev::Persistent receiver(self);
        HostNodeState* st = hostNodeStateOfValue(self);
        if (st && st->el) set(st->el, argAt(a, 0));
        return ev::undefined();
    });
}

std::string lowered(const dom::Element* el, const char* attr) { return util::toLower(el->getAttribute(attr)); }

// The nearest element, `el` first, for which `answer` is not negative.
bool inherited(const dom::Element* el, bool fallback, int (*answer)(const dom::Element*)) {
    for (; el; el = el->parentElement())
        if (const int v = answer(el); v >= 0) return v != 0;
    return fallback;
}

int translateState(const dom::Element* el) {
    if (!el->hasAttribute("translate")) return -1;
    const std::string v = lowered(el, "translate");
    return v.empty() || v == "yes" ? 1 : v == "no" ? 0 : -1;
}

int spellcheckState(const dom::Element* el) {
    if (!el->hasAttribute("spellcheck")) return -1;
    const std::string v = lowered(el, "spellcheck");
    return v.empty() || v == "true" ? 1 : v == "false" ? 0 : -1;
}

const char* editableState(const dom::Element* el) {
    if (!el->hasAttribute("contenteditable")) return "inherit";
    const std::string v = lowered(el, "contenteditable");
    return v.empty() || v == "true" ? "true" : v == "false" ? "false" : v == "plaintext-only" ? "plaintext-only" : "inherit";
}

int editable(const dom::Element* el) {
    const std::string v = editableState(el);
    return v == "inherit" ? -1 : v != "false";
}

double numberOr(const dom::Element* el, const char* attr, double fallback) {
    double v = 0;
    return attributeNumber(el, attr, v) ? v : fallback;
}

void writeNumber(dom::Element* el, const char* attr, Value v) {
    const double d = hostNumber(v);
    if (!std::isfinite(d)) ev::throwTypeError(std::string(attr) + ": the value is not a finite number");
    writeReflected(el, attr, ev::toUtf8(ev::fromDouble(d == 0 ? 0.0 : d)));
}

double progressMax(const dom::Element* el) {
    const double max = numberOr(el, "max", 1);
    return max > 0 ? max : 1;
}
double progressValue(const dom::Element* el) {
    return std::clamp(numberOr(el, "value", 0), 0.0, progressMax(el));
}

double meterMin(const dom::Element* el) { return numberOr(el, "min", 0); }
double meterMax(const dom::Element* el) { return std::max(numberOr(el, "max", 1), meterMin(el)); }
double withinMeter(const dom::Element* el, const char* attr, double fallback) {
    return std::clamp(numberOr(el, attr, fallback), meterMin(el), meterMax(el));
}
double meterLow(const dom::Element* el) { return withinMeter(el, "low", meterMin(el)); }

}  // namespace

std::string collapseSpaces(const std::string& s) {
    std::string out;
    bool pending = false;
    for (char c : s) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r') {
            pending = !out.empty();
            continue;
        }
        if (pending) out += ' ';
        pending = false;
        out += c;
    }
    return out;
}

void decorateNonce(ObjectBuilder& b) {
    // The nonce is the element's, not the attribute's: a page may set it
    // without the attribute showing it, until the attribute changes.
    b.accessor(
        "nonce",
        [](Value self, std::span<const Value>) -> Value {
            HostNodeState* st = hostNodeStateOfValue(self);
            if (!st || !st->el) return ev::undefined();
            const std::string& attr = st->el->getAttribute("nonce");
            return ev::fromUtf8(st->nonce && st->nonce->second == attr ? st->nonce->first : attr);
        },
        [](Value self, std::span<const Value> a) -> Value {
            const ev::Persistent receiver(self);
            const std::string text = hostDomString(argAt(a, 0));
            HostNodeState* st = hostNodeStateOfValue(receiver.get());
            if (st && st->el)
                st->nonce = std::make_unique<std::pair<std::string, std::string>>(text, st->el->getAttribute("nonce"));
            return ev::undefined();
        });
}

void decorateHtmlElementProto(ObjectBuilder& b) {
    decorateInnerText(b);
    decorateNonce(b);

    define(b, "hidden",
           [](dom::Element* el) -> Value {
               if (!el->hasAttribute("hidden")) return ev::fromBool(false);
               return lowered(el, "hidden") == "until-found" ? ev::fromUtf8("until-found") : ev::fromBool(true);
           },
           [](dom::Element* el, Value v) {
               if (v.isString() && util::toLower(ev::toUtf8(v)) == "until-found") writeReflected(el, "hidden", "until-found");
               else if (!ev::toBool(v)) removeReflected(el, "hidden");
               else writeReflected(el, "hidden", "");
           });
    define(b, "draggable",
           [](dom::Element* el) -> Value {
               const std::string v = lowered(el, "draggable");
               if (v == "true" || v == "false") return ev::fromBool(v == "true");
               // An image is draggable, and a link, with no attribute at all.
               const std::string tag = util::toLower(el->tagName());
               return ev::fromBool(tag == "img" || (tag == "a" && el->hasAttribute("href")));
           },
           [](dom::Element* el, Value v) { writeReflected(el, "draggable", ev::toBool(v) ? "true" : "false"); });
    define(b, "translate", [](dom::Element* el) { return ev::fromBool(inherited(el, true, translateState)); },
           [](dom::Element* el, Value v) { writeReflected(el, "translate", ev::toBool(v) ? "yes" : "no"); });
    define(b, "spellcheck", [](dom::Element* el) { return ev::fromBool(inherited(el, true, spellcheckState)); },
           [](dom::Element* el, Value v) { writeReflected(el, "spellcheck", ev::toBool(v) ? "true" : "false"); });
    // No access key is ever assigned, so there is none to describe.
    define(b, "accessKeyLabel", [](dom::Element*) { return ev::fromUtf8(""); });

    b.accessor(
        "contentEditable",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            return el ? ev::fromUtf8(editableState(el)) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            const ev::Persistent receiver(self);
            const std::string v = util::toLower(hostDomString(argAt(a, 0)));
            dom::Element* el = hostElementOf(receiver.get());
            if (!el) return ev::undefined();
            if (v == "inherit") removeReflected(el, "contenteditable");
            else if (v == "true" || v == "false" || v == "plaintext-only") writeReflected(el, "contenteditable", v);
            else return ev::throwValue(hostMakeDomError("SyntaxError", "contentEditable: '" + v + "' is not one of its values"));
            return ev::undefined();
        });
    define(b, "isContentEditable", [](dom::Element* el) { return ev::fromBool(inherited(el, false, editable)); });
}

void decorateTitleProto(ObjectBuilder& b) {
    b.accessor(
        "text",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            return el ? ev::fromUtf8(dom::childText(el)) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            const ev::Persistent receiver(self);
            const std::string text = hostDomString(argAt(a, 0));
            if (dom::Element* el = hostElementOf(receiver.get())) el->setTextContent(text);
            return ev::undefined();
        });
}

void decorateAnchorText(ObjectBuilder& b) {
    b.accessor(
        "text",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            return el ? ev::fromUtf8(el->textContent()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            const ev::Persistent receiver(self);
            const std::string text = hostDomString(argAt(a, 0));
            if (dom::Element* el = hostElementOf(receiver.get())) el->setTextContent(text);
            return ev::undefined();
        });
}

void decorateScriptProto(ObjectBuilder& b) {
    b.accessor(
        "text",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            return el ? ev::fromUtf8(dom::childText(el)) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            const ev::Persistent receiver(self);
            const std::string text = trustedSinkText(argAt(a, 0), TrustedKind::Script, "HTMLScriptElement text");
            if (dom::Element* el = hostElementOf(receiver.get())) el->setTextContent(text);
            return ev::undefined();
        });
    define(b, "async",
           [](dom::Element* el) { return ev::fromBool(el->scriptForceAsync() || el->hasAttribute("async")); },
           [](dom::Element* el, Value v) {
               el->setScriptForceAsync(false);
               if (ev::toBool(v)) writeReflected(el, "async", "");
               else removeReflected(el, "async");
           });
}

void decorateOptionProto(ObjectBuilder& b) {
    define(b, "selected", [](dom::Element* el) { return ev::fromBool(dom::isSelected(el)); },
           [](dom::Element* el, Value v) { dom::setSelected(el, ev::toBool(v)); });
    b.accessor(
        "text",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            return el ? ev::fromUtf8(dom::optionText(el)) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            const ev::Persistent receiver(self);
            const std::string text = hostDomString(argAt(a, 0));
            if (dom::Element* el = hostElementOf(receiver.get())) el->setTextContent(text);
            return ev::undefined();
        });
    b.accessor(
        "label",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            if (!el) return ev::undefined();
            return ev::fromUtf8(el->hasAttribute("label") ? el->getAttribute("label") : dom::optionText(el));
        },
        [](Value self, std::span<const Value> a) -> Value {
            const ev::Persistent receiver(self);
            const std::string text = hostDomString(argAt(a, 0));
            if (dom::Element* el = hostElementOf(receiver.get())) writeReflected(el, "label", text);
            return ev::undefined();
        });
    define(b, "index", [](dom::Element* el) -> Value {
        dom::Element* select = dom::selectOf(el);
        if (!select) return ev::fromDouble(0);
        const std::vector<dom::Element*> options = dom::optionsOf(select);
        const auto it = std::find(options.begin(), options.end(), el);
        return ev::fromDouble(it == options.end() ? 0.0 : static_cast<double>(it - options.begin()));
    });
}

void decorateProgressProto(ObjectBuilder& b) {
    decorateLabels(b);
    define(b, "value", [](dom::Element* el) { return ev::fromDouble(progressValue(el)); },
           [](dom::Element* el, Value v) { writeNumber(el, "value", v); });
    define(b, "position", [](dom::Element* el) {
        return ev::fromDouble(el->hasAttribute("value") ? progressValue(el) / progressMax(el) : -1.0);
    });
}

void decorateMeterProto(ObjectBuilder& b) {
    decorateLabels(b);
    const auto number = [&b](const char* name, double (*read)(const dom::Element*)) {
        define(b, name, [read](dom::Element* el) { return ev::fromDouble(read(el)); },
               [name](dom::Element* el, Value v) { writeNumber(el, name, v); });
    };
    number("min", meterMin);
    number("max", meterMax);
    number("value", [](const dom::Element* el) { return withinMeter(el, "value", 0); });
    number("low", meterLow);
    number("high", [](const dom::Element* el) { return std::max(withinMeter(el, "high", meterMax(el)), meterLow(el)); });
    number("optimum", [](const dom::Element* el) {
        return withinMeter(el, "optimum", meterMin(el) + (meterMax(el) - meterMin(el)) / 2);
    });
}

}  // namespace bro::bronze_host
