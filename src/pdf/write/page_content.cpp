#include "pdf/write/page_content.h"

#include "dom/element.h"
#include "layout/counter_style.h"
#include "pdf/write/doc.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace bro::pdf::write {

namespace {

bool space(char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }

std::string_view trim(std::string_view s) {
    while (!s.empty() && space(s.front())) s.remove_prefix(1);
    while (!s.empty() && space(s.back())) s.remove_suffix(1);
    return s;
}

// The string that begins with the quote at `i`, which is left after its end.
std::string quoted(std::string_view s, size_t& i) {
    const char quote = s[i++];
    std::string out;
    while (i < s.size() && s[i] != quote) {
        if (s[i] != '\\') {
            out += s[i++];
            continue;
        }
        if (++i >= s.size()) break;
        if (s[i] == '\n') {
            ++i;
        } else if (!std::isxdigit(static_cast<unsigned char>(s[i]))) {
            out += s[i++];
        } else {
            char32_t c = 0;
            for (int n = 0; n < 6 && i < s.size() && std::isxdigit(static_cast<unsigned char>(s[i])); ++n, ++i) {
                const char h = char(std::tolower(static_cast<unsigned char>(s[i])));
                c = c * 16 + char32_t(h <= '9' ? h - '0' : h - 'a' + 10);
            }
            if (i < s.size() && space(s[i])) ++i;
            out += utf8Of(c == 0 || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000) ? char32_t(0xFFFD) : c);
        }
    }
    if (i < s.size()) ++i;
    return out;
}

// Where the parenthesis at `i` is closed.
size_t closing(std::string_view s, size_t i) {
    int depth = 0;
    char quote = 0;
    for (; i < s.size(); ++i) {
        const char c = s[i];
        if (quote) {
            if (c == '\\') ++i;
            else if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '(') {
            ++depth;
        } else if (c == ')' && --depth == 0) {
            return i;
        }
    }
    return s.size();
}

std::string firstLetter(const std::string& text) {
    size_t end = text.empty() ? 0 : 1;
    while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) ++end;
    return text.substr(0, end);
}

} // namespace

std::vector<std::string_view> partsOf(std::string_view text) {
    std::vector<std::string_view> out;
    size_t from = 0;
    int depth = 0;
    char quote = 0;
    for (size_t i = 0; i <= text.size(); ++i) {
        const char c = i < text.size() ? text[i] : ',';
        if (i >= text.size() || (c == ',' && depth == 0 && !quote)) {
            out.push_back(trim(text.substr(from, std::min(i, text.size()) - from)));
            from = i + 1;
        } else if (quote) {
            if (c == '\\') ++i;
            else if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '(') {
            ++depth;
        } else if (c == ')') {
            --depth;
        }
    }
    return out;
}

std::vector<ContentPart> contentParts(std::string_view s) {
    std::vector<ContentPart> out;
    for (size_t i = 0; i < s.size();) {
        const char c = s[i];
        if (c == '"' || c == '\'') {
            ContentPart part;
            part.text = quoted(s, i);
            out.push_back(std::move(part));
        } else if (std::isalpha(static_cast<unsigned char>(c)) || c == '-') {
            std::string word;
            while (i < s.size() && (std::isalnum(static_cast<unsigned char>(s[i])) || s[i] == '-'))
                word += char(std::tolower(static_cast<unsigned char>(s[i++])));
            if (i >= s.size() || s[i] != '(') continue;   // none, normal
            const size_t end = closing(s, i);
            ContentPart part;
            part.function = std::move(word);
            for (const std::string_view a : partsOf(s.substr(i + 1, end - i - 1))) {
                size_t at = 0;
                part.args.push_back(!a.empty() && (a.front() == '"' || a.front() == '\'') ? quoted(a, at) : std::string(a));
            }
            i = std::min(end + 1, s.size());
            out.push_back(std::move(part));
        } else {
            ++i;
        }
    }
    return out;
}

std::string oneLine(std::string_view text) {
    std::string out;
    for (const char c : text) {
        if (!space(c)) out += c;
        else if (!out.empty() && out.back() != ' ') out += ' ';
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::string contentOf(const dom::Element* el, std::string_view value, const std::map<std::string, int, std::less<>>& counters) {
    std::string out;
    for (const ContentPart& p : contentParts(value)) {
        if (p.function.empty()) {
            out += p.text;
        } else if (p.function == "content") {
            const std::string what = p.arg(0, "text");
            if (what == "before" || what == "after") out += el->pseudoContent(what);
            else if (what == "first-letter") out += firstLetter(oneLine(el->textContent()));
            else out += oneLine(el->textContent());
        } else if (p.function == "attr") {
            out += el->getAttribute(p.arg(0));
        } else if (p.function == "counter" || p.function == "counters") {
            const auto at = counters.find(p.arg(0));
            out += htmlayout::layout::counterText(at == counters.end() ? 0 : at->second,
                                                  p.arg(p.function == "counter" ? 1 : 2, "decimal"));
        }
    }
    return out;
}

void Carried::give(const Flow& flow, float from, float to, std::vector<Sheet>& sheets, size_t first) {
    std::vector<bool> given(flow.sets.size(), false);
    const auto within = [&](const Flow::Set& s) { return s.top >= from - 0.5f && s.top < to; };
    // The sheet with what a set is in, where that is a figure away from its place.
    std::vector<size_t> away(flow.sets.size(), sheets.size());
    if (!flow.floats.empty())
        for (size_t i = first; i < sheets.size(); ++i)
            for (const Piece& piece : sheets[i].pieces)
                for (size_t at = 0; piece.figure && at < flow.sets.size(); ++at)
                    if (flow.sets[at].top >= piece.from - 0.05f && flow.sets[at].top < piece.to) away[at] = i;
    for (size_t i = first; i < sheets.size(); ++i) {
        Sheet& sheet = sheets[i];
        int step = 1;
        if (const auto it = sheet.style.own.find("counter-increment"); it != sheet.style.own.end())
            if (const size_t name = it->second.find("page"); name != std::string::npos) {
                const char* after = it->second.c_str() + name + 4;
                char* end = nullptr;
                const long n = std::strtol(after, &end, 10);
                if (end != after) step = int(n);
            }
        page_ += step;
        for (const auto& [name, value] : strings_) sheet.strings[name].entry = value;
        for (const auto& [name, element] : running_) sheet.running[name].entry = element;

        const auto put = [&](auto& assigned, const auto& value, float top) {
            if (!assigned.set) {
                assigned.first = value;
                assigned.set = true;
                assigned.atTop = !flow.hasContent(sheet.from, top);
            }
            assigned.last = value;
        };
        // What is set before the page's end is set on it; in the space a cut
        // dropped, on the next.
        const bool last = i + 1 == sheets.size();
        for (size_t at = 0; !sheet.kind.blank && at < flow.sets.size(); ++at) {
            const Flow::Set& s = flow.sets[at];
            // Beside a column that goes on to the next page, the one after it
            // begins on this one: what comes later is not always further down.
            if (given[at] || !within(s)) continue;
            if (away[at] < sheets.size() ? away[at] != i : !last && s.top >= sheet.to - 0.05f) continue;
            given[at] = true;
            switch (s.kind) {
                case Flow::Set::Kind::String:
                    put(sheet.strings[s.name], s.text, s.top);
                    strings_[s.name] = s.text;
                    break;
                case Flow::Set::Kind::Element:
                    put(sheet.running[s.name], s.element, s.top);
                    running_[s.name] = s.element;
                    break;
                case Flow::Set::Kind::Counter:
                    if (s.name == "page") page_ = s.value;
                    else counters_[s.name] = s.value;
                    break;
            }
        }
        sheet.counter = page_;
        sheet.counters = counters_;
    }
}

} // namespace bro::pdf::write
