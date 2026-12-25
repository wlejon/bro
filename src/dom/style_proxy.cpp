#include "dom/style_proxy.h"
#include "dom/style_shorthands.h"
#include "dom/element.h"
#include "dom/css_problems.h"
#include "dom/document.h"
#include "css/canonical_value.h"
#include "css/properties.h"
#include "css/text_values.h"
#include "css/value_functions.h"
#include <algorithm>
#include <cctype>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::dom {

namespace {

struct StyleAttrNoticeGuard {
    Document* doc = nullptr;
    Element* owner = nullptr;
    const StyleProxy& style;
    bool custom = false;  // a custom element, told of the write (Element::tellAttributeHook)
    bool had = false;
    std::string oldValue;

    explicit StyleAttrNoticeGuard(Element* el, const StyleProxy& proxy) : owner(el), style(proxy) {
        if (!el) return;
        custom = el->customDefined();
        Document* d = el->document();
        if (d && d->hasMutationObservers()) doc = d;
        if (!doc && !custom) return;
        had = el->hasAttribute("style");
        oldValue = proxy.attributeText();
    }
    ~StyleAttrNoticeGuard() {
        if (!owner || (!doc && !custom)) return;
        static const std::string kStyleAttr("style");
        if (custom) {
            const std::string now = style.attributeText();
            owner->tellAttributeHook(kStyleAttr, had ? &oldValue : nullptr, &now);
        }
        if (!doc) return;
        Document::MutationNotice notice;
        notice.kind = Document::MutationNotice::Kind::Attributes;
        notice.target = owner;
        notice.attributeName = &kStyleAttr;
        notice.oldValue = &oldValue;
        doc->notifyMutation(notice);
    }
};

constexpr std::string_view kImportant = " !important";
constexpr const char* kTextShorthands[] = {"white-space", "text-wrap", "text-spacing", "text-box"};

// The name a text property is kept under: `word-wrap` is overflow-wrap.
std::string keptName(const std::string& name) {
    const std::string_view now = htmlayout::css::aliasedProperty(name);
    return !now.empty() && htmlayout::css::isTextProperty(now) ? std::string(now) : name;
}

// Takes the `!important` off a value; whether there was one.
bool takeImportant(std::string& value) {
    const size_t bang = value.rfind('!');
    if (bang == std::string::npos || value.find_first_of("\"')", bang) != std::string::npos) return false;
    value.resize(bang);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.pop_back();
    return true;
}

// A value as CSS writes it.
std::string keptValue(const std::string& name, const std::string& value) {
    if (!htmlayout::css::isTextProperty(name)) return htmlayout::css::canonicalValue(name, value);
    if (htmlayout::css::hasValueFunctions(value)) return value;
    std::string bare = value;
    const bool important = takeImportant(bare);
    std::optional<std::string> written = htmlayout::css::textValue(name, bare);
    if (!written) return value;
    if (important) *written += kImportant;
    return std::move(*written);
}

// A text shorthand put together of what `properties` has of it, empty when
// that is not all of it or no value says it.
std::string shorthandOf(const StringFlatMap& properties, std::string_view shorthand) {
    size_t important = 0;
    std::string out = htmlayout::css::textShorthandValue(shorthand, [&](std::string_view longhand) {
        const auto it = properties.findView(longhand);
        if (it == properties.end() || htmlayout::css::hasValueFunctions(it->second)) return std::string();
        std::string value = it->second;
        important += takeImportant(value) ? 1 : 0;
        return value;
    });
    if (out.empty() || important == 0) return out;
    if (important != htmlayout::css::textShorthandLonghands(shorthand).size()) return {};
    return out + std::string(kImportant);
}

}  // namespace

StyleProxy::StyleProxy(Element* owner)
    : owner_(owner)
{
}

std::string StyleProxy::getProperty(const std::string& name) const {
    const std::string kept = keptName(name);
    auto it = properties_.find(kept);
    if (it != properties_.end() && !shorthandOverridden(properties_, kept)) return it->second;
    std::string value = shorthandOf(properties_, kept);
    if (value.empty()) value = valueByShorthands(properties_, kept);
    return value.empty() && it != properties_.end() ? it->second : value;
}

// The text shorthands are kept as their longhands, but for one with a var():
// what its longhands are is known only once that is.
void StyleProxy::put(const std::string& name, const std::string& value) {
    if (!htmlayout::css::isTextShorthand(name)) {
        // A shorthand goes last, over what it sets.
        if (eraseCovered(properties_, name)) properties_.erase(name);
        properties_[name] = value;
        return;
    }
    if (htmlayout::css::hasValueFunctions(value)) {
        erase(name);
        properties_[name] = value;
        return;
    }
    properties_.erase(name);
    std::string bare = value;
    const bool important = takeImportant(bare);
    for (auto& e : htmlayout::css::expandTextShorthand(name, bare)) {
        // Behind a shorthand kept whole, which it is to win over.
        properties_.erase(e.property);
        properties_[e.property] = important ? e.value + std::string(kImportant) : e.value;
    }
}

bool StyleProxy::erase(const std::string& name) {
    size_t gone = properties_.erase(name);
    for (const std::string_view longhand : htmlayout::css::textShorthandLonghands(name))
        gone += properties_.erase(std::string(longhand));
    return gone != 0;
}

// `inherit` on a property that does not normally inherit defeats the scoped
// restyle (see Document::noteForcedInherit). Expand shorthands before deciding:
// `font: inherit` is only inherited longhands, `background: inherit` is not.
void StyleProxy::noteIfForcedInherit(const std::string& name) {
    if (!owner_ || !owner_->document()) return;
    for (auto& e : htmlayout::css::expandShorthand(name, "inherit")) {
        if (!htmlayout::css::isInherited(e.property)) {
            owner_->document()->noteForcedInherit();
            return;
        }
    }
}

void StyleProxy::setProperty(const std::string& given, const std::string& text) {
    const std::string name = keptName(given), value = keptValue(name, text);
    // CSSOM: setting a property to the empty string removes it (so the cascade
    // falls back to author stylesheets). This is what `el.style.display = ''`
    // and setProperty(name, '') both mean — without it the empty declaration
    // lingers and shadows a stylesheet rule (e.g. a `.panel { display:flex }`).
    {
        size_t b = value.find_first_not_of(" \t\r\n");
        if (b == std::string::npos) { removeProperty(name); return; }
    }
    // Skip if value unchanged — avoids expensive style sync + layout
    if (getProperty(name) == value && !shorthandOverridden(properties_, name)) return;
    if (!checkInlineDeclaration(owner_, name, value)) return;
    StyleAttrNoticeGuard notice(owner_, *this);
    put(name, value);
    invalidateCssText();
    // `el.style.border = 'inherit'` ties this element to a parent property that
    // does not inherit, which is the one thing the scoped restyle cannot see.
    // (`font: inherit` does not count — every longhand it expands to inherits.)
    if (value == "inherit") noteIfForcedInherit(name);
    if (owner_) {
        if (auto* doc = owner_->document()) doc->invalidateHasAround(owner_, /*includeSelf=*/false);
        owner_->markInlineStyleDirty();
    }
}

void StyleProxy::removeProperty(const std::string& given) {
    const std::string name = keptName(given);
    const auto& longhands = htmlayout::css::textShorthandLonghands(name);
    if (properties_.find(name) == properties_.end() &&
        std::none_of(longhands.begin(), longhands.end(),
                     [&](std::string_view l) { return properties_.findView(l) != std::as_const(properties_).end(); }) &&
        !shorthandOverridden(properties_, name) && valueByShorthands(properties_, name).empty())
        return;
    StyleAttrNoticeGuard notice(owner_, *this);
    erase(name);
    eraseCovered(properties_, name);
    carveFromShorthands(properties_, name);
    invalidateCssText();
    if (owner_) {
        if (auto* doc = owner_->document()) doc->invalidateHasAround(owner_, /*includeSelf=*/false);
        owner_->markInlineStyleDirty();   // see setProperty
    }
}

const std::string& StyleProxy::cssText() const {
    if (!cssTextDirty_) return cssTextCache_;
    cssTextCache_.clear();
    const auto write = [this](std::string_view key, const std::string& val) {
        cssTextCache_ += key;
        cssTextCache_ += ": ";
        cssTextCache_ += val;
        cssTextCache_ += "; ";
    };
    std::vector<std::string_view> written;  // the longhands a shorthand has said
    const auto said = [&written](std::string_view l) { return std::find(written.begin(), written.end(), l) != written.end(); };
    for (const auto& [key, val] : properties_) {
        if (!key.starts_with("text-") && !key.starts_with("white-space-")) {
            write(key, val);
            continue;
        }
        for (const char* shorthand : kTextShorthands) {
            const auto& longhands = htmlayout::css::textShorthandLonghands(shorthand);
            if (said(key)) break;
            if (std::find(longhands.begin(), longhands.end(), key) == longhands.end() ||
                std::any_of(longhands.begin(), longhands.end(), said))
                continue;
            const std::string whole = shorthandOf(properties_, shorthand);
            if (whole.empty()) continue;
            write(shorthand, whole);
            written.insert(written.end(), longhands.begin(), longhands.end());
        }
        if (!said(key)) write(key, val);
    }
    // Remove trailing space if present
    if (!cssTextCache_.empty() && cssTextCache_.back() == ' ') {
        cssTextCache_.pop_back();
    }
    cssTextDirty_ = false;
    return cssTextCache_;
}

void StyleProxy::setCssText(const std::string& text) {
    StyleAttrNoticeGuard notice(owner_, *this);
    parse(text);
}

void StyleProxy::setAttributeText(const std::string& text) {
    StyleAttrNoticeGuard notice(owner_, *this);
    parse(text);
    given_ = text;
    asGiven_ = true;
}

void StyleProxy::parse(const std::string& written) {
    const bool comments = written.find("/*") != std::string::npos;
    const std::string bared = comments ? withoutComments(written) : std::string();
    const std::string& text = comments ? bared : written;
    properties_.clear();
    invalidateCssText();

    auto trim = [](std::string_view sv) -> std::string {
        size_t s = 0;
        while (s < sv.size() && std::isspace(static_cast<unsigned char>(sv[s]))) ++s;
        size_t e = sv.size();
        while (e > s && std::isspace(static_cast<unsigned char>(sv[e - 1]))) --e;
        return std::string(sv.substr(s, e - s));
    };

    // Parse "key: value; key: value; ..." while ignoring ';' inside quotes or parentheses.
    size_t start = 0;
    int parenDepth = 0;
    char quote = 0;
    const size_t n = text.size();
    for (size_t i = 0; i <= n; ++i) {
        if (i < n) {
            const char c = text[i];
            if (quote) {
                if (c == '\\' && i + 1 < n) { ++i; continue; }
                if (c == quote) quote = 0;
                continue;
            }
            if (c == '"' || c == '\'') { quote = c; continue; }
            if (c == '(' || c == '[' || c == '{') { ++parenDepth; continue; }
            if ((c == ')' || c == ']' || c == '}') && parenDepth > 0) { --parenDepth; continue; }
            if (c != ';' || parenDepth > 0) continue;
        }
        const std::string_view decl(text.data() + start, i - start);
        start = i + 1;
        const size_t colonPos = decl.find(':');
        if (colonPos == std::string_view::npos) continue;
        std::string key = trim(decl.substr(0, colonPos));
        std::string val = trim(decl.substr(colonPos + 1));
        if (key.rfind("--", 0) != 0) {
            for (char& ch : key) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        // (A custom property may be declared with nothing in it.)
        if (!key.empty() && (!val.empty() || key.starts_with("--")) && checkInlineDeclaration(owner_, key, val)) {
            const std::string kept = keptName(key);
            // An `!important` one before it stands.
            std::vector<StringFlatMap::value_type> stay;
            if (std::string bare = val; !takeImportant(bare)) {
                for (const auto& d : properties_)
                    if (std::string was = d.second; takeImportant(was) && (d.first == kept || shorthandCovers(kept, d.first)))
                        stay.push_back(d);
            }
            if (std::any_of(stay.begin(), stay.end(), [&](const auto& d) { return d.first == kept; })) continue;
            put(kept, keptValue(kept, val));
            for (auto& d : stay) properties_[d.first] = std::move(d.second);
            if (val == "inherit") noteIfForcedInherit(key);   // see setProperty
        }
    }

    if (owner_) {
        if (auto* doc = owner_->document()) doc->invalidateHasAround(owner_, /*includeSelf=*/false);
        owner_->markInlineStyleDirty();   // see setProperty
    }
}

bool StyleProxy::splitImportant(std::string& value) { return takeImportant(value); }

std::string StyleProxy::camelToKebab(const std::string& camel) {
    std::string result;
    for (size_t i = 0; i < camel.size(); ++i) {
        char c = camel[i];
        if (std::isupper(static_cast<unsigned char>(c))) {
            if (i > 0) {
                result += '-';
            }
            result += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        } else {
            result += c;
        }
    }
    return result;
}

std::string StyleProxy::kebabToCamel(const std::string& kebab) {
    std::string result;
    bool capitalizeNext = false;
    for (char c : kebab) {
        if (c == '-') {
            capitalizeNext = true;
        } else {
            if (capitalizeNext) {
                result += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                capitalizeNext = false;
            } else {
                result += c;
            }
        }
    }
    return result;
}

} // namespace bro::dom
