#include "dom/css_problems.h"

#include "css/check.h"
#include "dom/document.h"
#include "dom/element.h"
#include "util/log.h"

#include <atomic>
#include <cctype>
#include <mutex>
#include <set>

namespace bro::dom {
namespace {

std::atomic<std::string (*)()> g_callingLine{nullptr};

// Once for the process: a page is parsed again on a reload, and its cascade
// built again when the window is resized.
bool firstTime(const std::string& what) {
    static std::mutex mu;
    static auto* told = new std::set<std::string>();
    std::lock_guard lock(mu);
    return told->insert(what).second;
}

std::string says(const std::string& property, const std::string& value, htmlayout::css::DeclarationProblem problem,
                 const std::string& where) {
    using htmlayout::css::DeclarationProblem;
    const std::string near = htmlayout::css::nearestDeclaration(property, value);
    std::string s = problem == DeclarationProblem::UnknownProperty ? "bro has no CSS property '" + property + "'"
                                                                   : "'" + property + "' cannot be '" + value + "'";
    s += ", in " + where + ": it does nothing";
    if (!near.empty()) return s + "; is it '" + near + "'?";
    char* end = nullptr;
    if (problem == DeclarationProblem::BadValue && !value.empty() && (std::strtod(value.c_str(), &end), end != value.c_str() && *end == '\0'))
        s += "; a length needs its unit: '" + value + "px'";
    return s;
}

std::string nameOf(const Element* el) {
    std::string s = "<" + el->tagName();
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (const std::string id = el->getAttribute("id"); !id.empty()) s += "#" + id;
    else if (const std::string cls = el->getAttribute("class"); !cls.empty()) s += "." + cls.substr(0, cls.find(' '));
    return s + ">";
}

}  // namespace

void warnOfCssProblems(std::string (*callingLine)()) { g_callingLine = callingLine; }

void tellSheetProblem(const htmlayout::css::Stylesheet& sheet, const std::string& selector,
                      const htmlayout::css::Declaration& d) {
    if (!g_callingLine.load() || !firstTime(sheet.file + '\n' + selector + '\n' + d.property + '\n' + d.value)) return;
    LOG_WARN("%s\n    at %s:%u", says(d.property, d.value, d.problem, selector).c_str(),
             sheet.file.empty() ? "a style sheet" : sheet.file.c_str(), sheet.firstLine + d.line - 1);
}

bool checkInlineDeclaration(const Element* element, const std::string& property, const std::string& value) {
    using htmlayout::css::DeclarationProblem;
    // `!important` is no part of the value.
    std::string bare = value;
    if (const size_t bang = bare.rfind('!'); bang != std::string::npos && !property.starts_with("--")) {
        bare.resize(bang);
        while (!bare.empty() && bare.back() == ' ') bare.pop_back();
    }
    const DeclarationProblem problem = htmlayout::css::checkDeclaration(property, bare);
    if (problem == DeclarationProblem::None) return true;
    if (const auto callingLine = g_callingLine.load(); callingLine && firstTime("\n" + property + '\n' + bare)) {
        const Document* doc = element ? element->document() : nullptr;
        // The page's own markup is parsed before there is a script to have a line.
        const std::string line = doc && !doc->parsingPage() ? callingLine() : std::string();
        LOG_WARN("%s%s%s",
                 says(property, bare, problem, "the style of " + (element ? nameOf(element) : std::string("an element"))).c_str(),
                 line.empty() ? "" : "\n    at ", line.c_str());
    }
    return problem != DeclarationProblem::BadValue;
}

}  // namespace bro::dom
