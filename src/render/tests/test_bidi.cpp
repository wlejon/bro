// bro_bidi_test <directory>: render/bidi_levels.h and rule L2 against all of
// Unicode's own cases, BidiTest.txt and BidiCharacterTest.txt
// (https://www.unicode.org/Public/<version>/ucd/).

#include "render/bidi.h"
#include "render/bidi_levels.h"

#include <array>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

using namespace bro::render::bidi;

namespace {

constexpr const char* kNames[] = {"L", "R", "AL", "EN", "ES", "ET", "AN", "CS", "NSM", "BN", "B", "S", "WS", "ON",
                                  "LRE", "LRO", "RLE", "RLO", "PDF", "LRI", "RLI", "FSI", "PDI"};

struct Expected {
    std::vector<int> levels;   // -1: not said
    std::vector<int> order;
};
Expected expected;
long gCases = 0, gWrong = 0;

void check(const std::vector<uint8_t>& levels, const std::string& what) {
    ++gCases;
    bool right = levels.size() == expected.levels.size();
    std::vector<Level> kept;
    std::vector<int> at;
    for (size_t i = 0; right && i < levels.size(); ++i) {
        if (expected.levels[i] < 0) continue;
        right = levels[i] == expected.levels[i];
        kept.push_back(levels[i]), at.push_back(int(i));
    }
    if (right) {
        const std::vector<int32_t> order = reorderVisual(kept);
        right = order.size() == expected.order.size();
        for (size_t i = 0; right && i < order.size(); ++i) right = at[size_t(order[i])] == expected.order[i];
    }
    if (right || ++gWrong > 20) return;
    std::cout << "wrong: " << what << "\n  got:";
    for (const int l : levels) std::cout << ' ' << l;
    std::cout << '\n';
}

std::vector<int> numbers(const std::string& s) {
    std::istringstream in(s);
    std::vector<int> out;
    for (std::string w; in >> w;) out.push_back(w == "x" ? -1 : std::stoi(w));
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return std::cerr << "usage: bro_bidi_test <directory with BidiTest.txt and BidiCharacterTest.txt>\n", 2;
    const std::string dir = argv[1];
    std::vector<uint8_t> levels;
    std::string line;

    std::ifstream classes(dir + "/BidiTest.txt");
    while (std::getline(classes, line)) {
        if (line.empty() || line[0] == '#' || line[0] == '\r') continue;
        if (line.starts_with("@Levels:")) { expected.levels = numbers(line.substr(8)); continue; }
        if (line.starts_with("@Reorder:")) { expected.order = numbers(line.substr(9)); continue; }
        if (line[0] == '@') continue;
        const size_t semi = line.find(';');
        std::istringstream in(line.substr(0, semi));
        std::vector<Class> text;
        for (std::string w; in >> w;) {
            for (size_t c = 0; c < std::size(kNames); ++c) if (w == kNames[c]) text.push_back(Class(c));
        }
        const int bases = std::stoi(line.substr(semi + 1), nullptr, 16);
        for (int b = 0; b < 3; ++b) {
            if (!(bases >> b & 1)) continue;
            resolveLevels(text, b - 1, levels);
            check(levels, line + " base " + std::to_string(b - 1));
        }
    }

    std::ifstream characters(dir + "/BidiCharacterTest.txt");
    while (std::getline(characters, line)) {
        if (line.empty() || line[0] == '#' || line[0] == '\r') continue;
        std::array<std::string, 5> field;
        std::istringstream in(line);
        for (auto& f : field) std::getline(in, f, ';');
        std::istringstream points(field[0]);
        std::vector<uint32_t> text;
        for (std::string w; points >> w;) text.push_back(uint32_t(std::stoul(w, nullptr, 16)));
        expected = {numbers(field[3]), numbers(field[4])};
        const int base = std::stoi(field[1]);
        if (const int got = resolveLevels(text, base == 2 ? kAutoLevel : base, levels); got != std::stoi(field[2])) {
            levels.assign(1, uint8_t(got));
        }
        check(levels, line);
    }
    std::cout << gCases << " cases, " << gWrong << " wrong\n";
    return gCases > 0 && gWrong == 0 ? 0 : 1;
}
