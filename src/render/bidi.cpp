#include "render/bidi.h"

#include "render/bidi_levels.h"

#include <algorithm>
#include <numeric>

namespace bro::render::bidi {

namespace {

// Decode one UTF-8 sequence. Returns the codepoint and advances `i`. Malformed
// bytes decode as U+FFFD and consume one byte, so this can never loop forever
// or run past the end regardless of what the caller hands it.
uint32_t nextUtf8(std::string_view s, std::size_t& i) {
    const auto at = [&](std::size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned char c0 = at(i);
    std::size_t need = 0;
    uint32_t cp = 0;
    uint32_t minCp = 0;
    if ((c0 & 0x80) == 0x00)      { cp = c0;        need = 0; minCp = 0; }
    else if ((c0 & 0xE0) == 0xC0) { cp = c0 & 0x1F; need = 1; minCp = 0x80; }
    else if ((c0 & 0xF0) == 0xE0) { cp = c0 & 0x0F; need = 2; minCp = 0x800; }
    else if ((c0 & 0xF8) == 0xF0) { cp = c0 & 0x07; need = 3; minCp = 0x10000; }
    else                          { ++i; return 0xFFFD; }
    if (i + need >= s.size()) {
        // Truncated sequence at the end of the string.
        ++i;
        return 0xFFFD;
    }
    for (std::size_t k = 1; k <= need; ++k) {
        const unsigned char cc = at(i + k);
        if ((cc & 0xC0) != 0x80) { ++i; return 0xFFFD; }
        cp = (cp << 6) | (cc & 0x3F);
    }
    if (cp < minCp || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        ++i;
        return 0xFFFD;
    }
    i += need + 1;
    return cp;
}

// Characters rule L1 resets to the paragraph level when they trail a line:
// segment/paragraph separators, whitespace, and the isolate formatting
// characters. (L1 also names the characters *between* an isolate initiator and
// its PDI, which the caller cannot express in a per-byte flag; a trailing run
// of whitespace is what L1 is actually used for at a line end and is what this
// covers.)
bool isL1Resettable(uint32_t cp) {
    switch (cp) {
        case 0x0009: case 0x000A: case 0x000B: case 0x000C: case 0x000D:
        case 0x001C: case 0x001D: case 0x001E: case 0x001F:
        case 0x0020: case 0x0085: case 0x1680:
        case 0x2028: case 0x2029: case 0x205F: case 0x3000:
        case 0x2066: case 0x2067: case 0x2068: case 0x2069:  // LRI RLI FSI PDI
            return true;
        default:
            return (cp >= 0x2000 && cp <= 0x200A);
    }
}

} // namespace

bool isFormattingChar(uint32_t cp) {
    switch (cp) {
        case 0x200E:  // LRM
        case 0x200F:  // RLM
        case 0x061C:  // ALM
        case 0x202A:  // LRE
        case 0x202B:  // RLE
        case 0x202C:  // PDF
        case 0x202D:  // LRO
        case 0x202E:  // RLO
        case 0x2066:  // LRI
        case 0x2067:  // RLI
        case 0x2068:  // FSI
        case 0x2069:  // PDI
            return true;
        default:
            return false;
    }
}

bool isTriviallyLtr(std::string_view utf8) {
    // A conservative scan over raw bytes: everything below U+0590 is either
    // strong LTR, a number, or a neutral, and neutrals alone can never produce
    // a non-zero level under an LTR base. In UTF-8 that is exactly the bytes
    // < 0xD6, plus 0xD6 with a continuation below 0x90.
    for (std::size_t i = 0; i < utf8.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(utf8[i]);
        if (c < 0xD6) continue;
        if (c == 0xD6 && i + 1 < utf8.size() &&
            static_cast<unsigned char>(utf8[i + 1]) < 0x90) {
            continue;
        }
        return false;
    }
    return true;
}

std::string_view stripFormatting(std::string_view utf8, std::string& scratch) {
    // Fast path: the formatting characters are all 3-byte sequences beginning
    // 0xE2 0x80 / 0xE2 0x81, or the 2-byte U+061C (0xD8 0x9C). Nothing else can
    // match, so a byte scan decides "nothing to do" without decoding.
    bool any = false;
    for (std::size_t i = 0; i + 1 < utf8.size(); ++i) {
        const unsigned char a = static_cast<unsigned char>(utf8[i]);
        const unsigned char b = static_cast<unsigned char>(utf8[i + 1]);
        if ((a == 0xE2 && (b == 0x80 || b == 0x81)) || (a == 0xD8 && b == 0x9C)) {
            any = true;
            break;
        }
    }
    if (!any) return utf8;

    scratch.clear();
    scratch.reserve(utf8.size());
    std::size_t i = 0;
    while (i < utf8.size()) {
        const std::size_t start = i;
        const uint32_t cp = nextUtf8(utf8, i);
        if (isFormattingChar(cp)) continue;
        scratch.append(utf8.data() + start, i - start);
    }
    return scratch;
}

std::vector<LevelRun> Paragraph::runs() const {
    std::vector<LevelRun> out;
    if (levels.empty()) return out;
    std::size_t start = 0;
    for (std::size_t i = 1; i <= levels.size(); ++i) {
        if (i == levels.size() || levels[i] != levels[start]) {
            out.push_back(LevelRun{start, i, levels[start]});
            start = i;
        }
    }
    return out;
}

Paragraph resolveParagraph(std::string_view utf8, BaseDirection base, Override ov) {
    Paragraph out;
    out.paragraphLevel = (base == BaseDirection::RTL) ? 1 : 0;
    if (utf8.empty()) return out;

    // Nothing here can resolve to anything but level 0 under an LTR base, as
    // almost all text is.
    if (base != BaseDirection::RTL && ov == Override::Normal && isTriviallyLtr(utf8)) {
        out.levels.assign(utf8.size(), 0);
        out.resettableToParagraph.assign(utf8.size(), false);
        std::size_t i = 0;
        while (i < utf8.size()) {
            const std::size_t s = i;
            const uint32_t cp = nextUtf8(utf8, i);
            if (isL1Resettable(cp)) {
                for (std::size_t k = s; k < i; ++k) out.resettableToParagraph[k] = true;
            }
        }
        return out;
    }

    // Levels are resolved on characters and told by the byte.
    std::vector<uint32_t> text;
    std::vector<std::size_t> starts;
    text.reserve(utf8.size()), starts.reserve(utf8.size() + 1);
    for (std::size_t i = 0; i < utf8.size();) {
        starts.push_back(i);
        text.push_back(nextUtf8(utf8, i));
    }
    starts.push_back(utf8.size());

    std::vector<Level> levels;
    const int asked = base == BaseDirection::Auto ? kAutoLevel : base == BaseDirection::RTL ? 1 : 0;
    out.paragraphLevel = static_cast<Level>(resolveLevels(text, asked, levels));
    // Rule X6 for every character: none has a level but the paragraph's.
    if (ov == Override::Override) levels.assign(text.size(), out.paragraphLevel);

    out.levels.assign(utf8.size(), 0);
    out.resettableToParagraph.assign(utf8.size(), false);
    for (std::size_t c = 0; c < text.size(); ++c) {
        for (std::size_t b = starts[c]; b < starts[c + 1]; ++b) {
            out.levels[b] = levels[c];
            out.resettableToParagraph[b] = isL1Resettable(text[c]);
        }
    }
    out.uniform = true;
    for (Level l : out.levels) {
        if (l != out.levels[0]) { out.uniform = false; break; }
    }
    return out;
}

std::vector<int32_t> reorderVisual(const std::vector<Level>& runLevels) {
    std::vector<int32_t> out(runLevels.size());
    std::iota(out.begin(), out.end(), 0);
    if (runLevels.empty()) return out;
    const auto [least, most] = std::minmax_element(runLevels.begin(), runLevels.end());
    // From the highest level to the lowest odd one, every stretch at that
    // level or above turned round.
    for (int l = *most; l >= (*least | 1); --l) {
        for (std::size_t i = 0; i < out.size();) {
            if (runLevels[i] < l) { ++i; continue; }
            std::size_t e = i;
            while (e < out.size() && runLevels[e] >= l) ++e;
            std::reverse(out.begin() + i, out.begin() + e);
            i = e;
        }
    }
    return out;
}

} // namespace bro::render::bidi
