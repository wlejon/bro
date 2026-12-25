#include "pdf/write/labels.h"

#include "layout/counter_style.h"
#include "pdf/write/doc.h"
#include "pdf/write/page_content.h"

#include <string_view>

namespace bro::pdf::write {

namespace {

// The style the page's number is in on a sheet; empty where it is not said.
std::string styleOn(const Sheet& sheet) {
    for (const auto& [box, declared] : sheet.style.boxes) {
        const auto content = declared.find("content");
        if (content == declared.end()) continue;
        for (const ContentPart& part : contentParts(content->second))
            if (part.function == "counter" && part.arg(0) == "page") return part.arg(1, "decimal");
    }
    return {};
}

// PDF's name for it; 0: it has none that counts the same as far as `value`.
char letterOf(std::string_view style, int value) {
    if (value < 1) return 0;
    if (style == "decimal") return 'D';
    if (style == "lower-roman" && value < 4000) return 'r';
    if (style == "upper-roman" && value < 4000) return 'R';
    if ((style == "lower-alpha" || style == "lower-latin") && value <= 26) return 'a';
    if ((style == "upper-alpha" || style == "upper-latin") && value <= 26) return 'A';
    return 0;
}

} // namespace

std::string pageLabels(const std::vector<Sheet>& sheets) {
    // A sheet that does not say is as the one before; the first ones, as the
    // first that does.
    std::string style = "decimal";
    for (const Sheet& s : sheets)
        if (const std::string said = styleOn(s); !said.empty()) {
            style = said;
            break;
        }
    std::string nums;
    bool plain = true;
    char before = 0;
    int last = 0;
    for (size_t i = 0; i < sheets.size(); ++i) {
        if (const std::string said = styleOn(sheets[i]); !said.empty()) style = said;
        const int value = sheets[i].counter;
        const char letter = letterOf(style, value);
        plain = plain && letter == 'D' && value == int(i) + 1;
        if (letter == 0) {
            nums += std::to_string(i) + " << /P " + textString(htmlayout::layout::counterText(value, style)) + " >> ";
        } else if (letter != before || value != last + 1) {
            nums += std::to_string(i) + " << /S /" + letter + " /St " + std::to_string(value) + " >> ";
        }
        before = letter;
        last = value;
    }
    return plain ? std::string() : "<< /Nums [ " + nums + "] >>";
}

} // namespace bro::pdf::write
