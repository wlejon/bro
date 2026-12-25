#include "layout/form_validation.h"
#include "dom/form_validity_hook.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "layout/control_value.h"
#include "layout/date_value.h"
#include "layout/typed_date.h"
#include "layout/form_control.h"

#include <cmath>
#include <cstdint>
#include <iterator>
#include <utility>

namespace bro::layout {

namespace {

bool tagIs(const dom::Element* el, const char* lower, const char* upper) {
    if (!el) return false;
    const std::string& t = el->tagName();
    return t == lower || t == upper;
}

// utf-16 code-unit count, which is what `value.length` reports and therefore
// what minlength / maxlength count.
size_t utf16Units(const std::string& s) {
    size_t units = 0;
    for (size_t i = 0; i < s.size(); ) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80)        { i += 1; units += 1; }
        else if (c < 0xE0)   { i += 2; units += 1; }
        else if (c < 0xF0)   { i += 3; units += 1; }
        else                 { i += 4; units += 2; }  // astral: a surrogate pair
    }
    return units;
}

// A required select's first option, when that is a prompt and no answer: a
// drop-down's, with an empty value, straight in the select.
const dom::Element* placeholderOption(const dom::Element* select) {
    if (select->hasAttribute("multiple") || dom::displaySizeOf(select) != 1) return nullptr;
    const std::vector<dom::Element*> options = dom::optionsOf(select);
    if (options.empty() || options.front()->parentNode() != select || !dom::optionValue(options.front()).empty())
        return nullptr;
    return options.front();
}

bool isMissing(const dom::Element* el) {
    if (!el->hasAttribute("required")) return false;
    if (dom::isHtmlTag(el, "SELECT")) {
        const dom::Element* placeholder = placeholderOption(el);
        for (const dom::Element* o : dom::optionsOf(el))
            if (o != placeholder && dom::isSelected(o) && !dom::isOptionDisabled(o)) return false;
        return true;
    }
    if (dom::isHtmlTag(el, "TEXTAREA")) return dom::liveValue(el).empty();
    const dom::InputKind kind = dom::inputKindOf(el);
    if (!dom::requiredApplies(kind)) return false;
    if (kind == dom::InputKind::Checkbox) return !dom::isChecked(el);
    if (kind == dom::InputKind::File) return el->selectedFiles().empty();
    if (kind != dom::InputKind::Radio) return dom::liveValue(el).empty();
    // Any member of the group checked satisfies every one.
    for (const dom::Element* e : dom::radioGroupOf(el))
        if (dom::isChecked(e)) return false;
    return true;
}

PatternTester& defaultTester() {
    static PatternTester t;
    return t;
}

}  // namespace

void setDefaultPatternTester(PatternTester tester) {
    defaultTester() = std::move(tester);
}

bool willValidate(const dom::Element* el) {
    if (!el) return false;
    if (dom::isHtmlTag(el, "INPUT")) {
        const dom::InputKind kind = dom::inputKindOf(el);
        if (kind == dom::InputKind::Hidden || kind == dom::InputKind::Button || kind == dom::InputKind::Reset ||
            el->hasAttribute("readonly"))
            return false;
    } else if (dom::isHtmlTag(el, "BUTTON")) {
        if (dom::buttonKindOf(el) != dom::ButtonKind::Submit) return false;
    } else if (dom::isHtmlTag(el, "TEXTAREA") || dom::isFormAssociatedCustom(el)) {
        if (el->hasAttribute("readonly")) return false;
    } else if (!dom::isHtmlTag(el, "SELECT")) {
        return false;
    }
    if (dom::isDisabledControl(el)) return false;
    for (const dom::Element* p = el->parentElement(); p; p = p->parentElement())
        if (dom::isHtmlTag(p, "DATALIST")) return false;
    return true;
}

std::string controlValue(dom::Element* el) { return el ? formValue(el) : std::string(); }

ValidityReport computeValidity(dom::Element* el, const PatternTester& testPattern) {
    ValidityReport r;
    if (!el) return r;
    if (dom::isFormAssociatedCustom(el)) {
        // Its class decides, by internals.setValidity().
        bool* const flags[] = {&r.valueMissing, &r.typeMismatch, &r.patternMismatch, &r.tooShort,
                               &r.tooLong, &r.rangeUnderflow, &r.rangeOverflow, &r.stepMismatch,
                               &r.badInput, &r.customError};
        const uint32_t bits = el->internals()->validityBits;
        for (size_t i = 0; i < std::size(flags); ++i) *flags[i] = (bits >> i & 1u) != 0;
        return r;
    }
    if (!el->customValidity().empty()) r.customError = true;
    const bool input = dom::isHtmlTag(el, "INPUT"), area = dom::isHtmlTag(el, "TEXTAREA");
    if (!input && !area && !dom::isHtmlTag(el, "SELECT")) return r;

    r.valueMissing = isMissing(el);
    if (!input && !area) return r;
    r.badInput = dom::hasBadInput(el);

    const dom::InputKind type = dom::inputKindOf(el);
    const std::string value = dom::liveValue(el);
    if (value.empty()) return r;

    const bool line = input && (type == dom::InputKind::Email || dom::selectionApplies(el));
    if (input && type == dom::InputKind::Url) r.typeMismatch = !isAbsoluteUrl(value);
    if (input && type == dom::InputKind::Email) {
        for (const std::string& address : emailAddresses(el, value))
            if (!isEmailAddress(address)) r.typeMismatch = true;
    }

    const PatternTester& tester = testPattern ? testPattern : defaultTester();
    if (line && tester && el->hasAttribute("pattern")) {
        const std::string& pattern = el->getAttribute("pattern");
        const std::vector<std::string> parts =
            type == dom::InputKind::Email ? emailAddresses(el, value) : std::vector<std::string>{value};
        for (const std::string& part : parts)
            if (!tester(pattern, part)) r.patternMismatch = true;
    }

    // A length counts only against what the user typed.
    if ((line || area) && dom::wasTyped(el)) {
        const auto length = static_cast<int64_t>(utf16Units(value));
        const int least = lengthLimit(el, "minlength"), most = lengthLimit(el, "maxlength");
        r.tooShort = least >= 0 && length < least;
        r.tooLong = most >= 0 && length > most;
    }

    if (const ValueKind kind = valueKindOf(el); kind != ValueKind::None) {
        const double num = parseControlValue(kind, value);
        if (std::isnan(num)) return r;
        const ValueRange range = valueRangeOf(el, kind);
        if (range.min > range.max && kind == ValueKind::Time) {
            // From min past midnight to max.
            r.rangeUnderflow = r.rangeOverflow = !range.contains(num);
        } else {
            r.rangeUnderflow = num < range.min;
            r.rangeOverflow = num > range.max;
        }
        r.stepMismatch = !range.onStep(num);
    }
    return r;
}

void installValidityForSelectors() {
    dom::setValueSanitizer(&sanitizeValue);
    dom::setTypedReader([](const dom::Element* el, dom::InputKind kind, std::string text) {
        const ValueKind k = valueKindOf(el);
        return isDateKind(k) ? typedDateValue(k, text) : sanitizeValue(el, kind, std::move(text));
    });
    dom::setFormValidityHook([](dom::Element* el) -> dom::Element::Validity {
        if (!willValidate(el)) return {};
        const ValidityReport r = computeValidity(el);
        const bool ranged = valueKindOf(el) != ValueKind::None &&
                            (el->hasAttribute("min") || el->hasAttribute("max") ||
                             dom::inputKindOf(el) == dom::InputKind::Range);
        const uint8_t range = !ranged ? 0 : r.rangeUnderflow || r.rangeOverflow ? 2 : 1;
        return {static_cast<uint8_t>(r.valid() ? 1 : 2), range};
    });
}

std::string defaultValidationMessage(const ValidityReport& r, dom::Element* el) {
    if (dom::isFormAssociatedCustom(el)) return r.valid() ? std::string() : el->internals()->validationMessage;
    if (r.customError && el) return el->customValidity();
    if (r.valueMissing)    return "Please fill out this field.";
    if (r.typeMismatch)    return "Please enter a value of the correct type.";
    if (r.patternMismatch) return "Please match the requested format.";
    if (r.tooShort)        return "Please lengthen this text.";
    if (r.tooLong)         return "Please shorten this text.";
    if (r.rangeUnderflow)  return "Value is below the minimum.";
    if (r.rangeOverflow)   return "Value is above the maximum.";
    if (r.stepMismatch)    return "Please select a valid value.";
    if (r.badInput)        return "Please enter a valid value.";
    return std::string();
}

void collectFormElements(dom::Element* form, std::vector<dom::Element*>& out) {
    if (!dom::isHtmlTag(form, "FORM")) return;
    auto isControl = [](const dom::Element* e) {
        return tagIs(e, "input", "INPUT") || tagIs(e, "select", "SELECT") ||
               tagIs(e, "textarea", "TEXTAREA") || tagIs(e, "button", "BUTTON") ||
               tagIs(e, "fieldset", "FIELDSET") || tagIs(e, "object", "OBJECT") ||
               tagIs(e, "output", "OUTPUT") || dom::isFormAssociatedCustom(e);
    };

    // The walk starts at the top of the form's tree rather than at the form,
    // because `form="id"` associates a control that lives anywhere in it.
    auto walk = [&](auto& self, const dom::Node* under) -> void {
        for (dom::Node* n : under->childNodes()) {
            if (n->nodeType() != dom::NodeType::Element) continue;
            auto* e = static_cast<dom::Element*>(n);
            if (isControl(e) && dom::formOwner(e) == form) out.push_back(e);
            self(self, e);
        }
    };
    walk(walk, dom::treeRootOf(form));
}

}  // namespace bro::layout
