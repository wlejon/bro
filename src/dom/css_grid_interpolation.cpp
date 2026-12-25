// grid-template-rows and -columns between two values (Grid §7.2.5): lists of the
// same shape combine track by track, lengths and percentages through calc(),
// flex factors with flex factors, minmax() and fit-content() by their arguments;
// a pair of tracks of different kinds, and the line names, are of the nearer end.

#include "dom/css_interpolation.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::dom {

namespace {

// Splits at white space, or at commas, outside brackets.
std::vector<std::string> splitTokens(std::string_view s, bool commas) {
    std::vector<std::string> out;
    std::string cur;
    int depth = 0;
    const auto flush = [&] {
        while (!cur.empty() && std::isspace(static_cast<unsigned char>(cur.back()))) cur.pop_back();
        if (!cur.empty()) out.push_back(cur);
        cur.clear();
    };
    for (char c : s) {
        const bool space = std::isspace(static_cast<unsigned char>(c)) != 0;
        if (depth == 0 && (commas ? c == ',' : space)) {
            flush();
            continue;
        }
        if (space && cur.empty()) continue;
        if (!commas && depth == 0 && c == '[') flush();
        if (c == '(' || c == '[') ++depth;
        if (c == ')' || c == ']') --depth;
        cur += c;
        if (!commas && depth == 0 && c == ']') flush();
    }
    flush();
    return out;
}

// "name(inner)" taken apart; false for anything else.
bool functionOf(const std::string& text, std::string& name, std::string& inner) {
    const size_t open = text.find('(');
    if (open == std::string::npos || open == 0 || text.back() != ')') return false;
    name = text.substr(0, open);
    inner = text.substr(open + 1, text.size() - open - 2);
    return true;
}

std::string number(double v) {
    std::ostringstream oss;
    const float f = static_cast<float>(v);
    oss << (f == 0 ? 0.0f : f);
    return oss.str();
}

using Terms = std::vector<std::pair<std::string, double>>;   // unit, amount

void addTerm(Terms& terms, const std::string& unit, double v) {
    for (auto& t : terms)
        if (t.first == unit) {
            t.second += v;
            return;
        }
    terms.emplace_back(unit, v);
}

bool numberTerm(const std::string& text, double sign, Terms& terms) {
    char* end = nullptr;
    const double v = std::strtod(text.c_str(), &end);
    if (end == text.c_str()) return false;
    std::string unit(end);
    if (unit.empty() && v == 0) unit = "px";
    if (unit.empty() || unit.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ%") != std::string::npos)
        return false;
    addTerm(terms, unit, sign * v);
    return true;
}

// A length, a percentage, or a calc() that is a sum of them.
bool termsOf(const std::string& text, Terms& terms) {
    std::string name, inner;
    if (!functionOf(text, name, inner)) return numberTerm(text, 1, terms);
    if (name != "calc") return false;
    const auto parts = splitTokens(inner, false);
    if (parts.size() % 2 == 0) return false;
    for (size_t i = 0; i < parts.size(); i += 2) {
        const std::string op = i ? parts[i - 1] : "+";
        if ((op != "+" && op != "-") || !numberTerm(parts[i], op == "-" ? -1 : 1, terms)) return false;
    }
    return true;
}

// The sum as CSS writes it. A length of zero beside a percentage is left out;
// a percentage of zero beside a length still makes the size one with percentages.
std::string termsText(Terms terms) {
    if (terms.size() > 1)
        std::erase_if(terms, [](const auto& t) { return t.first != "%" && static_cast<float>(t.second) == 0; });
    std::stable_partition(terms.begin(), terms.end(), [](const auto& t) { return t.first != "%"; });
    if (terms.empty()) return "0px";
    if (terms.size() == 1) return number(std::max(0.0, terms[0].second)) + terms[0].first;
    std::string out = "calc(";
    for (size_t i = 0; i < terms.size(); ++i) out += (i ? " + " : "") + number(terms[i].second) + terms[i].first;
    return out + ")";
}

// a * wa + b * wb, or, where the two do not combine, b if `second` and else a.
struct Mix {
    double wa, wb;
    bool second;
};

std::string mixTrack(const std::string& a, const std::string& b, const Mix& mix) {
    const std::string& near = mix.second ? b : a;
    std::string na, ia, nb, ib;
    const bool fa = functionOf(a, na, ia), fb = functionOf(b, nb, ib);
    if (fa && fb && na == nb && (na == "minmax" || na == "fit-content")) {
        const auto xs = splitTokens(ia, true), ys = splitTokens(ib, true);
        if (xs.empty() || xs.size() != ys.size()) return near;
        std::string out = na + "(";
        for (size_t i = 0; i < xs.size(); ++i) out += (i ? ", " : "") + mixTrack(xs[i], ys[i], mix);
        return out + ")";
    }
    Terms ta, tb;
    if (!termsOf(a, ta) || !termsOf(b, tb)) return near;
    const auto flex = [](const Terms& t) { return t.size() == 1 && t[0].first == "fr"; };
    if (flex(ta) != flex(tb)) return near;
    Terms sum;
    for (const auto& [unit, v] : ta) addTerm(sum, unit, v * mix.wa);
    for (const auto& [unit, v] : tb) addTerm(sum, unit, v * mix.wb);
    return termsText(std::move(sum));
}

// False when the lists are not of one shape: as many tracks, and each repeat()
// opposite one of the same count and as many tracks.
bool mixLists(const std::string& a, const std::string& b, const Mix& mix, bool nested, std::string& out) {
    const auto xs = splitTokens(a, false), ys = splitTokens(b, false);
    const auto tracksOf = [](const std::vector<std::string>& list) {
        std::vector<const std::string*> tracks;
        for (const auto& t : list)
            if (t[0] != '[') tracks.push_back(&t);
        return tracks;
    };
    const auto ta = tracksOf(xs), tb = tracksOf(ys);
    if (ta.empty() || ta.size() != tb.size()) return false;
    std::vector<std::string> mixed;
    for (size_t i = 0; i < ta.size(); ++i) {
        if (!nested && (*ta[i] == "none" || *tb[i] == "none" || *ta[i] == "subgrid" || *tb[i] == "subgrid")) return false;
        std::string na, ia, nb, ib;
        const bool ra = functionOf(*ta[i], na, ia) && na == "repeat";
        const bool rb = functionOf(*tb[i], nb, ib) && nb == "repeat";
        if (ra != rb) return false;
        if (!ra) {
            mixed.push_back(mixTrack(*ta[i], *tb[i], mix));
            continue;
        }
        const auto pa = splitTokens(ia, true), pb = splitTokens(ib, true);
        if (nested || pa.size() != 2 || pb.size() != 2 || pa[0] != pb[0]) return false;
        if (!std::isdigit(static_cast<unsigned char>(pa[0][0]))) return false;   // auto-fill, auto-fit
        std::string inner;
        if (!mixLists(pa[1], pb[1], mix, true, inner)) return false;
        mixed.push_back("repeat(" + pa[0] + ", " + inner + ")");
    }
    out.clear();
    size_t next = 0;
    for (const auto& t : mix.second ? ys : xs) {
        if (!out.empty()) out += ' ';
        out += t[0] == '[' ? t : mixed[next++];
    }
    return true;
}

}  // namespace

bool isGridTrackList(const std::string& property) {
    return property == "grid-template-columns" || property == "grid-template-rows";
}

bool interpolateGridTracks(const std::string& from, const std::string& to, float t, std::string& out) {
    return mixLists(from, to, {1.0 - t, t, t >= 0.5f}, false, out);
}

bool addGridTracks(const std::string& underlying, const std::string& value, std::string& out) {
    return mixLists(underlying, value, {1.0, 1.0, true}, false, out);
}

}  // namespace bro::dom
