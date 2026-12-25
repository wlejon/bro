#include "pdf/read/structure.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace bro::pdf::read {

namespace {

constexpr float kEdge = 0.11f;   // of the page's height: where running lines stand

bool atEdge(const PageOf& page, const Paragraph& p) {
    return p.table < 0 && p.lines.size() <= 3 && (p.box.bottom < page.height * kEdge || p.box.top > page.height * (1 - kEdge));
}

/// To know a running line by: a page's number differs, the rest does not.
std::string masked(const std::string& text) {
    std::string out;
    for (const char c : text) {
        const bool digit = c >= '0' && c <= '9';
        if (!digit) out.push_back(c == '\t' || c == '\n' ? ' ' : c);
        else if (out.empty() || out.back() != '#') out.push_back('#');
    }
    return out;
}

/// Few enough words, set to stand out, and not a sentence.
bool standsOut(const Paragraph& p) {
    if (p.table >= 0 || p.item || p.lines.size() > 3 || p.text.size() > 240 || p.text.find('\t') != std::string::npos) return false;
    const auto isLetter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || static_cast<unsigned char>(c) >= 0x80; };
    return std::any_of(p.text.begin(), p.text.end(), isLetter);
}

bool ends(const std::string& s, char c) { return !s.empty() && s.back() == c; }

} // namespace

const char* nameOf(Role r) {
    switch (r) {
    case Role::Heading: return "heading";
    case Role::Item: return "item";
    case Role::Table: return "table";
    case Role::Header: return "header";
    case Role::Footer: return "footer";
    default: return "text";
    }
}

Styles stylesOf(const std::vector<PageOf>& pages) {
    Styles out;
    std::map<int, size_t> sizes;   // half points -> characters
    size_t bold = 0, all = 0;
    std::map<std::string, size_t> edges;
    for (const PageOf& page : pages) {
        std::set<std::string> here;
        for (const Paragraph& p : page.text->paragraphs) {
            sizes[static_cast<int>(std::lround(p.size * 2))] += p.text.size();
            all += p.text.size();
            bold += p.bold ? p.text.size() : 0;
            if (atEdge(page, p)) here.insert(masked(p.text));
        }
        for (const std::string& s : here) ++edges[s];
    }
    size_t most = 0;
    for (const auto& [size, count] : sizes)
        if (count > most) {
            most = count;
            out.body = static_cast<float>(size) / 2;
        }
    out.boldBody = bold * 2 > all;
    const size_t often = std::max<size_t>(2, pages.size() * 3 / 10);
    for (const auto& [text, count] : edges) if (count >= often) out.running.push_back(text);

    std::vector<float> above;
    for (const PageOf& page : pages)
        for (const Paragraph& p : page.text->paragraphs)
            if (p.size > out.body * 1.12f && standsOut(p) && !std::binary_search(out.running.begin(), out.running.end(), masked(p.text))) above.push_back(p.size);
    std::sort(above.rbegin(), above.rend());
    for (const float s : above) if (out.headings.empty() || s < out.headings.back() * 0.94f) out.headings.push_back(s);
    return out;
}

Block blockOf(const PageOf& page, const Paragraph& p, const Styles& styles) {
    if (p.table >= 0) return {Role::Table, 0};
    if (atEdge(page, p) && std::binary_search(styles.running.begin(), styles.running.end(), masked(p.text)))
        return {p.box.center().y < page.height / 2 ? Role::Header : Role::Footer, 0};
    if (standsOut(p)) {
        if (p.size > styles.body * 1.12f) {
            int level = 1;
            for (const float s : styles.headings) if (p.size < s * 0.94f) ++level;
            return {Role::Heading, std::min(level, 6)};
        }
        // As large as the text around it, but bold and on a line of its own.
        if (p.bold && !styles.boldBody && p.size > styles.body * 0.95f && p.lines.size() <= 2 && !ends(p.text, '.') && !ends(p.text, ',') && !ends(p.text, ';'))
            return {Role::Heading, std::min(static_cast<int>(styles.headings.size()) + 1, 6)};
    }
    return {p.item ? Role::Item : Role::Text, 0};
}

} // namespace bro::pdf::read
