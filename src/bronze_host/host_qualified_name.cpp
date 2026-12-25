// See host_qualified_name.h.

#include "bronze_host/host_qualified_name.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_values.h"

#include <algorithm>
#include <string_view>

namespace bro::bronze_host {

namespace {

constexpr std::string_view kSpaceOrNul(" \t\n\f\r\0", 6);

bool hasAny(const std::string& s, std::string_view bad) {
    return s.find_first_of(kSpaceOrNul) != std::string::npos || s.find_first_of(bad) != std::string::npos;
}

bool isAlpha(unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

}  // namespace

bool isValidElementLocalName(const std::string& name) {
    if (name.empty()) return false;
    const auto first = static_cast<unsigned char>(name[0]);
    // What the HTML parser could have made.
    if (isAlpha(first)) return !hasAny(name, "/>");
    if (first != ':' && first != '_' && first < 0x80) return false;
    return std::all_of(name.begin() + 1, name.end(), [](char ch) {
        const auto c = static_cast<unsigned char>(ch);
        return isAlpha(c) || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == ':' || c == '_' || c >= 0x80;
    });
}

bool isValidAttributeLocalName(const std::string& name) { return !name.empty() && !hasAny(name, "/=>"); }

QualifiedName validateQualifiedName(const std::string& ns, const std::string& name, NameContext context) {
    QualifiedName out{{}, name};
    const size_t colon = name.find(':');
    bool valid = true;
    if (colon != std::string::npos) {
        out.prefix = name.substr(0, colon);
        out.local = name.substr(colon + 1);
        valid = !out.prefix.empty() && !hasAny(out.prefix, "/>");
    }
    valid = valid && (context == NameContext::Element ? isValidElementLocalName(out.local)
                                                      : isValidAttributeLocalName(out.local));
    if (!valid)
        ev::throwValue(hostMakeDomError("InvalidCharacterError", "'" + name + "' is not a valid qualified name."));

    const bool xmlns = name == "xmlns" || out.prefix == "xmlns";
    if ((ns.empty() && !out.prefix.empty()) || (out.prefix == "xml" && ns != "http://www.w3.org/XML/1998/namespace") ||
        xmlns != (ns == "http://www.w3.org/2000/xmlns/"))
        ev::throwValue(
            hostMakeDomError("NamespaceError", "The namespace '" + ns + "' does not allow the name '" + name + "'."));
    return out;
}

}  // namespace bro::bronze_host
