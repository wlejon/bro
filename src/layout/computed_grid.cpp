// getComputedStyle's grid properties. grid-template-rows and -columns of a laid
// out grid container are its used tracks ("[a] 100px [b c] 0px"), the implicit
// ones too; without a box, and for the rest, the declared value in computed form.

#include "layout/computed_style.h"

#include "css/properties.h"
#include "layout/formatting_context.h"
#include "layout/grid_tracks.h"
#include "layout/grid_used.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace bro::layout {

namespace {

std::string px(float v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.6gpx", v == 0 ? 0.0f : v);
    return buf;
}

// Splits on `sep` (white space for ' ') outside brackets and strings.
std::vector<std::string> split(std::string_view s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    int depth = 0;
    char quote = 0;
    const auto flush = [&] {
        while (!cur.empty() && std::isspace(static_cast<unsigned char>(cur.back()))) cur.pop_back();
        if (!cur.empty()) out.push_back(cur);
        cur.clear();
    };
    for (char c : s) {
        if (quote) {
            cur += c;
            if (c == quote) {
                quote = 0;
                if (sep == ' ' && depth == 0) flush();
            }
            continue;
        }
        const bool space = std::isspace(static_cast<unsigned char>(c)) != 0;
        if (depth == 0 && (sep == ' ' ? space : c == sep)) {
            flush();
            continue;
        }
        if (sep == ' ' && depth == 0 && (c == '[' || c == '"' || c == '\'')) flush();
        if (space && cur.empty()) continue;
        if (c == '"' || c == '\'') quote = c;
        if (c == '(' || c == '[') ++depth;
        if (c == ')' || c == ']') --depth;
        cur += c;
        if (sep == ' ' && depth == 0 && c == ']') flush();
    }
    flush();
    return out;
}

std::string join(const std::vector<std::string>& parts, const char* between) {
    std::string out;
    for (const auto& p : parts) {
        if (!out.empty()) out += between;
        out += p;
    }
    return out;
}

std::string tracksText(const std::string& value, float fontSize);

// One track size with its lengths in px; a percentage or an fr as it is.
std::string trackText(const std::string& token, float fontSize) {
    const size_t open = token.find('(');
    const std::string name = token.substr(0, open);
    if (open != std::string::npos && token.back() == ')' && (name == "minmax" || name == "fit-content" || name == "repeat")) {
        auto args = split(std::string_view(token).substr(open + 1, token.size() - open - 2), ',');
        for (size_t i = 0; i < args.size(); ++i)
            if (name != "repeat" || i > 0) args[i] = tracksText(args[i], fontSize);
        return name + "(" + join(args, ", ") + ")";
    }
    if (token.find('%') != std::string::npos || token.ends_with("fr")) return token[0] == '.' ? "0" + token : token;
    const bool length = std::isdigit(static_cast<unsigned char>(token[0])) || token[0] == '.' || token[0] == '+' ||
                        open != std::string::npos;
    if (!length) return token;
    const float v = htmlayout::layout::resolveLength(token, 0.0f, fontSize);
    return px(v > 0 ? v : 0.0f);
}

std::string tracksText(const std::string& value, float fontSize) {
    std::vector<std::string> out;
    // Each bracket of a subgrid's list is a line of its own.
    if (value.starts_with("subgrid")) return join(split(value, ' '), " ");
    for (const auto& t : split(value, ' ')) {
        if (t[0] != '[') {
            out.push_back(trackText(t, fontSize));
            continue;
        }
        const auto names = split(std::string_view(t).substr(1, t.size() - 2), ' ');
        if (names.empty()) continue;
        // The names of one line written in two brackets are in one.
        if (!out.empty() && out.back()[0] == '[') {
            out.back().pop_back();
            out.back() += " " + join(names, " ") + "]";
        } else {
            out.push_back("[" + join(names, " ") + "]");
        }
    }
    return join(out, " ");
}

std::string usedTracks(const htmlayout::layout::GridUsedAxis& axis) {
    std::string out;
    const auto add = [&out](const std::string& s) {
        if (!out.empty()) out += ' ';
        out += s;
    };
    const int tracks = static_cast<int>(axis.sizes.size());
    for (int i = 0; i <= tracks; ++i) {
        const int line = i - axis.explicitStart;
        if (line >= 0 && line < static_cast<int>(axis.names.size()) && !axis.names[static_cast<size_t>(line)].empty())
            add("[" + join(axis.names[static_cast<size_t>(line)], " ") + "]");
        if (i < tracks) add(px(axis.sizes[static_cast<size_t>(i)]));
    }
    return tracks == 0 ? "none" : out;
}

// The strings of grid-template-areas, a cell apart by one space, `...` as `.`.
std::string areasText(const std::string& value) {
    if (htmlayout::layout::parseAreas(value).rows == 0) return "none";
    std::vector<std::string> rows;
    for (const auto& row : split(value, ' ')) {
        if (row.size() < 2) continue;
        std::vector<std::string> cells;
        std::string cur;
        for (size_t i = 1; i < row.size(); ++i) {
            const char c = i + 1 < row.size() ? row[i] : ' ';
            const bool space = std::isspace(static_cast<unsigned char>(c)) != 0;
            if (!cur.empty() && (space || (c == '.') != (cur[0] == '.'))) {
                cells.push_back(cur[0] == '.' ? "." : cur);
                cur.clear();
            }
            if (!space) cur += c;
        }
        rows.push_back("\"" + join(cells, " ") + "\"");
    }
    return join(rows, " ");
}

std::string flowText(const std::string& value) {
    const bool column = value.find("column") != std::string::npos, dense = value.find("dense") != std::string::npos;
    if (column) return dense ? "column dense" : "column";
    return dense ? "dense" : "row";
}

// A <custom-ident> alone, which an omitted end line repeats.
bool nameOnly(const std::string& line) {
    return line != "auto" && line.find_first_of(" (") == std::string::npos &&
           !std::isdigit(static_cast<unsigned char>(line[0])) &&
           !(line[0] == '-' && line.size() > 1 && std::isdigit(static_cast<unsigned char>(line[1])));
}

// The lines, less those at the end that say what leaving them out would.
std::string linesText(std::vector<std::string> lines) {
    // Of row-start / column-start / row-end / column-end, what each falls back to.
    const auto implied = [&](size_t i) {
        const std::string& from = lines[i == 3 ? 1 : 0];
        return nameOnly(from) ? from : std::string("auto");
    };
    while (lines.size() > 1 && lines.back() == implied(lines.size() - 1)) lines.pop_back();
    return join(lines, " / ");
}

}  // namespace

std::string computedGridValue(const std::string& prop, const std::string& value, float fontSize,
                              const htmlayout::layout::LayoutBox& box) {
    if (prop == "grid-template-columns" || prop == "grid-template-rows") {
        if (box.grid) return usedTracks(prop == "grid-template-columns" ? box.grid->columns : box.grid->rows);
        return value.empty() ? "none" : tracksText(value, fontSize);
    }
    if (prop == "grid-auto-columns" || prop == "grid-auto-rows") return value.empty() ? "auto" : tracksText(value, fontSize);
    if (prop == "grid-template-areas") return areasText(value);
    if (prop == "grid-auto-flow") return flowText(value);
    if (prop == "grid-row-start" || prop == "grid-row-end" || prop == "grid-column-start" || prop == "grid-column-end") {
        const auto lines = htmlayout::css::expandShorthand("grid-row", value);
        return lines.empty() ? "auto" : lines[0].value;
    }
    return value;
}

bool computedGridShorthand(const std::string& prop, const std::function<std::string(const std::string&)>& get,
                           std::string& out) {
    if (prop == "grid-area") {
        out = linesText({get("grid-row-start"), get("grid-column-start"), get("grid-row-end"), get("grid-column-end")});
        return true;
    }
    if (prop == "grid-row" || prop == "grid-column") {
        out = linesText({get(prop + "-start"), get(prop + "-end")});
        return true;
    }
    if (prop != "grid" && prop != "grid-template") return false;
    const std::string rows = get("grid-template-rows"), columns = get("grid-template-columns");
    const std::string areas = get("grid-template-areas");
    if (prop == "grid") {
        const std::string autoRows = get("grid-auto-rows"), autoColumns = get("grid-auto-columns");
        const std::string flow = get("grid-auto-flow");
        if (autoRows != "auto" || autoColumns != "auto" || flow != "row") {
            out.clear();
            if (areas != "none") return true;
            const bool column = flow.starts_with("column"), dense = flow.ends_with("dense");
            const std::string word = dense ? "auto-flow dense" : "auto-flow";
            const std::string& sizes = column ? autoColumns : autoRows;
            const std::string part = sizes == "auto" ? word : word + " " + sizes;
            if (column && autoRows == "auto") out = rows + " / " + part;
            if (!column && autoColumns == "auto") out = part + " / " + columns;
            return true;
        }
    }
    if (areas == "none") {
        out = rows == "none" && columns == "none" ? "none" : rows + " / " + columns;
        return true;
    }
    // Each string with the names before its row, the row's size and the names after.
    const auto strings = split(areas, ' ');
    size_t next = 0;
    std::vector<std::string> parts;
    for (const auto& t : split(rows, ' ')) {
        if (t[0] == '[') {
            parts.push_back(t);
            continue;
        }
        if (next < strings.size()) parts.push_back(strings[next++]);
        if (t != "auto") parts.push_back(t);
    }
    out = next == strings.size() ? join(parts, " ") : std::string();
    if (!out.empty() && columns != "none") out += " / " + columns;
    return true;
}

}  // namespace bro::layout
