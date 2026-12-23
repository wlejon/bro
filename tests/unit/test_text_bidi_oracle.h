#pragma once

// M47 Track 4A: Real-code formal oracles for Text Shaping, UAX #9 Bidi, and Caret Hit-Testing:
//   1. bro::render::bidi::resolveParagraph + reorderVisual + isTriviallyLtr + stripFormatting:
//      - Byte-length & UTF-8 multi-byte codepoint level consistency
//      - Exact maximal contiguous runs() partition & uniform predicate
//      - Override::Override strict uniformity
//      - isTriviallyLtr zero-false-positive soundness across RTL, brackets, & bidi controls
//      - stripFormatting exactness & idempotence
//      - Independent textbook UAX#9 Rule L2 reference oracle: exact bijection, order equality,
//        and sub-run split invariance over curated + pseudo-random level sequences (up to level 125).
//   2. bro::render::TextShapingEngine + ShapedRun:
//      - Finite width/bounds/inkBounds across ASCII, ligatures, combining marks, Arabic, Hebrew,
//        mixed bidi, 4-byte UTF-8 emojis, tabs, and multiple CSS letter/word Spacing configs
//      - Visual cluster pen-x monotonicity, cluster byte-span invariants, cluster-edge snapping
//      - xToByteOffset boundary soundness & clamping, pure-LTR monotonicity & round-trip,
//        pure-RTL anti-monotonicity, and cache-hit / spacing invariance.

#include "render/bidi.h"
#include "render/font_fallback.h"
#include "render/shaped_run.h"
#include "render/system_font_mgr.h"

#include <include/core/SkFont.h>
#include <include/core/SkFontStyle.h>
#include <include/core/SkTypeface.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <numeric>
#include <string>
#include <string_view>
#include <vector>

namespace bro::text_bidi_oracle {

namespace {

int gFail = 0;

void expect(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "FAIL [text_bidi_oracle]: " << msg << std::endl;
        ++gFail;
    }
}

// Decode next valid UTF-8 codepoint starting at `pos`; advances `pos` by byte length.
// Returns false on invalid UTF-8 sequence (still advances `pos` by 1).
bool decodeUtf8Step(std::string_view s, std::size_t& pos, uint32_t& outCp, std::size_t& outLen) noexcept {
    if (pos >= s.size()) return false;
    const uint8_t b0 = static_cast<uint8_t>(s[pos]);
    if (b0 < 0x80u) {
        outCp = b0; outLen = 1; pos += 1; return true;
    }
    if ((b0 & 0xE0u) == 0xC0u && pos + 1 < s.size()) {
        const uint8_t b1 = static_cast<uint8_t>(s[pos + 1]);
        if ((b1 & 0xC0u) == 0x80u) {
            outCp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
            if (outCp >= 0x80u) { outLen = 2; pos += 2; return true; }
        }
    } else if ((b0 & 0xF0u) == 0xE0u && pos + 2 < s.size()) {
        const uint8_t b1 = static_cast<uint8_t>(s[pos + 1]);
        const uint8_t b2 = static_cast<uint8_t>(s[pos + 2]);
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
            outCp = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
            if (outCp >= 0x800u && !(outCp >= 0xD800u && outCp <= 0xDFFFu)) {
                outLen = 3; pos += 3; return true;
            }
        }
    } else if ((b0 & 0xF8u) == 0xF0u && pos + 3 < s.size()) {
        const uint8_t b1 = static_cast<uint8_t>(s[pos + 1]);
        const uint8_t b2 = static_cast<uint8_t>(s[pos + 2]);
        const uint8_t b3 = static_cast<uint8_t>(s[pos + 3]);
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u) {
            outCp = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
            if (outCp >= 0x10000u && outCp <= 0x10FFFFu) { outLen = 4; pos += 4; return true; }
        }
    }
    outCp = 0xFFFDu; outLen = 1; pos += 1;
    return false;
}

// Independent textbook UAX #9 Rule L2 reference implementation:
// From maxLevel down to lowest odd level, reverse every maximal contiguous span
// whose resolved level is >= currentLevel.
std::vector<int32_t> referenceUax9RuleL2(const std::vector<render::bidi::Level>& levels) {
    const std::size_t n = levels.size();
    std::vector<int32_t> order(n);
    std::iota(order.begin(), order.end(), 0);
    if (n <= 1) return order;

    uint8_t maxLvl = 0;
    uint8_t minOdd = 255;
    for (uint8_t l : levels) {
        if (l > maxLvl) maxLvl = l;
        if ((l & 1u) != 0 && l < minOdd) minOdd = l;
    }
    if (minOdd == 255) return order;

    for (int lvl = static_cast<int>(maxLvl); lvl >= static_cast<int>(minOdd); --lvl) {
        std::size_t i = 0;
        while (i < n) {
            if (levels[static_cast<std::size_t>(order[i])] < static_cast<uint8_t>(lvl)) {
                ++i;
                continue;
            }
            std::size_t j = i;
            while (j < n && levels[static_cast<std::size_t>(order[j])] >= static_cast<uint8_t>(lvl)) ++j;
            std::reverse(order.begin() + static_cast<std::ptrdiff_t>(i),
                         order.begin() + static_cast<std::ptrdiff_t>(j));
            i = j;
        }
    }
    return order;
}

void checkReorderVisualAgainstReference(const std::vector<render::bidi::Level>& levels) {
    const std::vector<int32_t> got = render::bidi::reorderVisual(levels);
    const std::vector<int32_t> ref = referenceUax9RuleL2(levels);
    expect(got.size() == levels.size(), "reorderVisual size equals input level count");

    // Bijection check: every logical index in [0, n) appears exactly once.
    std::vector<uint8_t> seen(levels.size(), 0);
    for (int32_t idx : got) {
        expect(idx >= 0 && static_cast<std::size_t>(idx) < levels.size(), "reorderVisual index in range");
        if (idx >= 0 && static_cast<std::size_t>(idx) < levels.size()) {
            expect(seen[static_cast<std::size_t>(idx)] == 0, "reorderVisual index unique (bijection)");
            seen[static_cast<std::size_t>(idx)] = 1;
        }
    }
    expect(got == ref, "reorderVisual matches independent UAX#9 Rule L2 reference");

    // Sub-run split invariance: duplicating every run into 2 equal-level halves must
    // preserve exact visual ordering (even-level sub-runs stay left-to-right, odd-level reverse).
    if (!levels.empty() && levels.size() <= 32) {
        std::vector<render::bidi::Level> split;
        split.reserve(levels.size() * 2);
        for (auto l : levels) { split.push_back(l); split.push_back(l); }
        const std::vector<int32_t> splitOrder = render::bidi::reorderVisual(split);
        expect(splitOrder.size() == split.size(), "split reorderVisual size");
        std::vector<int32_t> collapsed;
        collapsed.reserve(levels.size());
        for (std::size_t v = 0; v < splitOrder.size(); v += 2) {
            const int32_t a = splitOrder[v] / 2;
            const int32_t b = splitOrder[v + 1] / 2;
            expect(a == b, "split equal-level halves remain adjacent in visual order");
            const bool expectReversed = (levels[static_cast<std::size_t>(a)] & 1u) != 0;
            expect(expectReversed ? (splitOrder[v] > splitOrder[v + 1]) : (splitOrder[v] < splitOrder[v + 1]),
                   "split halves order respects run parity");
            collapsed.push_back(a);
        }
        expect(collapsed == got, "splitting runs into equal-level sub-runs preserves visual order");
    }
}

void checkBidiParagraphOracle() {
    using namespace render::bidi;

    const std::vector<std::string> corpus = {
        "",
        "Hello, world!",
        "   leading and trailing   ",
        "office fluffy first 12345",
        "e\xCC\x81 a\xCC\x88 o\xCC\x82",  // combining accents
        "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D \xD7\xA2\xD7\x95\xD7\x9C\xD7\x9D",  // Hebrew "שלום עולם"
        "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 \xD8\xA8\xD8\xA7\xD9\x84\xD8\xB9\xD8\xA7\xD9\x84\xD9\x85",  // Arabic
        "abc 123 \xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 456 \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D def",
        "a(\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7[123])b",  // paired brackets across RTL
        "(\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D (world))",
        // Explicit bidi formatting controls: RLO, PDF, LRI, RLI, FSI, PDI, LRM, RLM, ALM
        "ab\xE2\x80\xAE" "cd\xE2\x80\xAC" "ef",
        "\xE2\x81\xA7" "abc\xE2\x81\xA9" " \xE2\x81\xA6\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D\xE2\x81\xA9",
        "123\xE2\x80\x8F" "456\xE2\x80\x8E" "789\xD8\x9C" "0",
        // 4-byte UTF-8 emojis (surrogate pairs in UTF-16) mixed with RTL
        "\xF0\x9F\x9A\x80 \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D \xF0\x9F\x8C\x8D!",
        // Arabic with diacritics (tashkeel) + digits
        "\xD9\x85\xD9\x8E\xD8\xB1\xD9\x92\xD8\xAD\xD9\x8E\xD8\xA8\xD9\x8B\xD8\xA7 2026   ",
        // Malformed UTF-8 bytes mixed with valid RTL/LTR must never crash or break invariants
        std::string("abc\xFF\xFE\xD7\xA9\x80" "123", 11),
    };

    const BaseDirection dirs[] = {BaseDirection::LTR, BaseDirection::RTL, BaseDirection::Auto};
    const Override ovs[] = {Override::Normal, Override::Override};

    for (const std::string& s : corpus) {
        // 1. stripFormatting exactness & idempotence
        std::string scratch1, scratch2;
        std::string_view stripped = stripFormatting(s, scratch1);
        std::string_view stripped2 = stripFormatting(stripped, scratch2);
        expect(stripped == stripped2, "stripFormatting is idempotent");
        {
            std::string expectedStripped;
            std::size_t p = 0;
            while (p < s.size()) {
                const std::size_t start = p;
                uint32_t cp = 0; std::size_t len = 0;
                decodeUtf8Step(s, p, cp, len);
                if (!isFormattingChar(cp)) expectedStripped.append(s.data() + start, len);
            }
            expect(stripped == expectedStripped, "stripFormatting removes exactly isFormattingChar codepoints");
        }

        // 2. isTriviallyLtr soundness: if true, LTR resolution MUST be uniform level 0!
        const bool trivLtr = isTriviallyLtr(s);
        if (trivLtr) {
            const Paragraph pLtr = resolveParagraph(s, BaseDirection::LTR, Override::Normal);
            expect(pLtr.paragraphLevel == 0 && pLtr.uniform,
                   "isTriviallyLtr implies uniform paragraphLevel == 0 under LTR");
            for (Level l : pLtr.levels) expect(l == 0, "isTriviallyLtr implies every byte resolves to level 0");
        }

        // 3. Full (BaseDirection x Override) invariant checks
        for (BaseDirection dir : dirs) {
            for (Override ov : ovs) {
                const Paragraph p = resolveParagraph(s, dir, ov);
                expect(p.paragraphLevel == 0 || p.paragraphLevel == 1, "paragraphLevel is 0 or 1");
                expect(p.levels.size() == s.size(), "levels.size() == utf8.size()");
                expect(p.resettableToParagraph.size() == s.size(), "resettableToParagraph.size() == utf8.size()");

                // Multi-byte UTF-8 codepoints must have uniform resolved level across all bytes.
                std::size_t pos = 0;
                while (pos < s.size()) {
                    const std::size_t start = pos;
                    uint32_t cp = 0; std::size_t len = 0;
                    if (decodeUtf8Step(s, pos, cp, len)) {
                        for (std::size_t k = 1; k < len; ++k) {
                            expect(p.levels[start + k] == p.levels[start],
                                   "all bytes of a multi-byte UTF-8 codepoint share one bidi level");
                        }
                    }
                }

                // Override::Override must force every byte to paragraphLevel.
                if (ov == Override::Override) {
                    expect(p.uniform, "Override::Override produces uniform paragraph");
                    for (Level l : p.levels) {
                        expect(l == p.paragraphLevel, "Override::Override forces every byte to paragraphLevel");
                    }
                }

                // runs() forms an exact maximal contiguous partition of [0, s.size()).
                const auto runs = p.runs();
                expect(p.uniform == (runs.size() <= 1), "uniform == (runs.size() <= 1)");
                std::size_t cursor = 0;
                for (std::size_t ri = 0; ri < runs.size(); ++ri) {
                    expect(runs[ri].start == cursor && runs[ri].start < runs[ri].end && runs[ri].end <= s.size(),
                           "runs() contiguous non-empty partition");
                    if (ri > 0) expect(runs[ri].level != runs[ri - 1].level, "adjacent runs() have distinct levels");
                    for (std::size_t b = runs[ri].start; b < runs[ri].end; ++b) {
                        expect(p.levels[b] == runs[ri].level, "runs() level matches byte levels");
                    }
                    cursor = runs[ri].end;
                }
                expect(cursor == s.size(), "runs() covers entire input");

                std::vector<Level> runLevels;
                runLevels.reserve(runs.size());
                for (const auto& r : runs) runLevels.push_back(r.level);
                checkReorderVisualAgainstReference(runLevels);
            }
        }
    }

        // 4. Explicit UAX #9 semantic checks (non-vacuous: a constant-level stub MUST fail)
        // Rule P2/P3 (Auto base direction) + RTL strong letters resolve to odd levels.
        {
            const std::string heb = "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D \xD7\xA2\xD7\x95\xD7\x9C\xD7\x9D";
            const Paragraph pAuto = resolveParagraph(heb, BaseDirection::Auto, Override::Normal);
            expect(pAuto.paragraphLevel == 1, "Auto base direction selects RTL (1) for Hebrew-first text");
            expect((pAuto.levels[0] & 1u) == 1u, "Hebrew letter resolves to odd level under Auto");

            const Paragraph pLtr = resolveParagraph(heb, BaseDirection::LTR, Override::Normal);
            expect(pLtr.paragraphLevel == 0, "Explicit LTR base direction keeps paragraphLevel == 0");
            expect((pLtr.levels[0] & 1u) == 1u, "Hebrew letter inside LTR paragraph resolves to odd level");

            const std::string ltrFirst = "abc 123 \xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 456 \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D def";
            const Paragraph pMix = resolveParagraph(ltrFirst, BaseDirection::Auto, Override::Normal);
            expect(pMix.paragraphLevel == 0, "Auto base direction selects LTR (0) for Latin-first text");
            expect(pMix.levels[0] == 0, "leading Latin 'a' resolves to level 0");
            const std::size_t posAr = ltrFirst.find("\xD9\x85");
            const std::size_t pos456 = ltrFirst.find("456");
            const std::size_t posHeb = ltrFirst.find("\xD7\xA9");
            const std::size_t posDef = ltrFirst.find("def");
            expect(posAr != std::string::npos && (pMix.levels[posAr] & 1u) == 1u, "Arabic run resolves to odd level");
            expect(pos456 != std::string::npos && pMix.levels[pos456] == 2u, "digits between RTL words resolve to level 2");
            expect(posHeb != std::string::npos && (pMix.levels[posHeb] & 1u) == 1u, "Hebrew run resolves to odd level");
            expect(posDef != std::string::npos && pMix.levels[posDef] == 0u, "trailing Latin 'def' resolves to level 0");

            const std::string arDigits = "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 2026";
            const Paragraph pAr = resolveParagraph(arDigits, BaseDirection::Auto, Override::Normal);
            const std::size_t pos2026 = arDigits.find("2026");
            expect(pAr.paragraphLevel == 1 && pAr.levels[0] == 1u &&
                   pos2026 != std::string::npos && pAr.levels[pos2026] == 2u,
                   "digits inside Arabic RTL paragraph resolve to level 2");

            // Explicit RLO/PDF override forces Latin 'cd' to odd level, and stripFormatting removes controls.
            const std::string rlo = "ab\xE2\x80\xAE" "cd\xE2\x80\xAC" "ef";
            const Paragraph pRlo = resolveParagraph(rlo, BaseDirection::LTR, Override::Normal);
            const std::size_t posC = rlo.find('c');
            const std::size_t posE = rlo.find('e');
            expect(pRlo.levels[0] == 0u && posC != std::string::npos && (pRlo.levels[posC] & 1u) == 1u &&
                   posE != std::string::npos && pRlo.levels[posE] == 0u,
                   "RLO/PDF forces enclosed Latin bytes to odd level without leaking past PDF");
            std::string strippedBuf;
            expect(stripFormatting(rlo, strippedBuf) == "abcdef",
                   "stripFormatting removes RLO and PDF leaving exact payload");

            // isTriviallyLtr positive and negative classification.
            expect(isTriviallyLtr(""), "isTriviallyLtr('') == true");
            expect(isTriviallyLtr("Hello, world! 123"), "isTriviallyLtr(ASCII) == true");
            expect(!isTriviallyLtr(heb), "isTriviallyLtr(Hebrew) == false");
            expect(!isTriviallyLtr(ltrFirst), "isTriviallyLtr(mixed Arabic/Hebrew) == false");
            expect(!isTriviallyLtr(rlo), "isTriviallyLtr(RLO control) == false");

            // resettableToParagraph semantics (both trivial-LTR fast path and ICU path).
            const std::string wsAscii = "a \t\xC2\xA0" "b";
            const Paragraph pWsLtr = resolveParagraph(wsAscii, BaseDirection::LTR, Override::Normal);
            expect(!pWsLtr.resettableToParagraph[0], "'a' is not resettable (fast path)");
            expect(pWsLtr.resettableToParagraph[1] && pWsLtr.resettableToParagraph[2],
                   "ASCII space and tab are resettable (fast path)");
            expect(!pWsLtr.resettableToParagraph[3] && !pWsLtr.resettableToParagraph[4],
                   "NBSP (U+00A0) is not resettable (fast path)");

            const std::string wsBidi = "\xD7\xA9 \xC2\xA0\xE2\x81\xA6" "a";
            const Paragraph pWsBidi = resolveParagraph(wsBidi, BaseDirection::RTL, Override::Normal);
            expect(!pWsBidi.resettableToParagraph[0], "Hebrew letter is not resettable (ICU path)");
            expect(pWsBidi.resettableToParagraph[2], "ASCII space is resettable (ICU path)");
            expect(!pWsBidi.resettableToParagraph[3], "NBSP is not resettable (ICU path)");
            expect(pWsBidi.resettableToParagraph[5], "LRI (U+2066) is resettable (ICU path)");
        }

    // 5. Deterministic fuzzing of reorderVisual across 200 adversarial & random level sequences (0..125).
    checkReorderVisualAgainstReference({});
    checkReorderVisualAgainstReference({0});
    checkReorderVisualAgainstReference({1});
    checkReorderVisualAgainstReference({0, 1, 2, 1, 0});
    checkReorderVisualAgainstReference({1, 2, 3, 2, 1, 0, 1, 2, 125, 124, 1});
    uint64_t rng = 0x517CC1B727220A95ULL;
    auto nextU32 = [&]() -> uint32_t {
        rng ^= rng >> 12;
        rng ^= rng << 25;
        rng ^= rng >> 27;
        return static_cast<uint32_t>((rng * 0x2545F4914F6CDD1DULL) >> 32);
    };
    for (int trial = 0; trial < 200; ++trial) {
        const std::size_t len = 1 + (nextU32() % 24u);
        std::vector<Level> lvls(len);
        const uint8_t maxChoice = (trial % 4 == 0) ? 125u : 6u;
        for (std::size_t i = 0; i < len; ++i) {
            lvls[i] = static_cast<Level>(nextU32() % (maxChoice + 1u));
        }
        checkReorderVisualAgainstReference(lvls);
    }
}

void checkShapedRunCaretOracle() {
    using namespace render;
    SkFontMgr* fm = systemFontMgr();
    expect(fm != nullptr, "systemFontMgr() available for ShapedRun oracle");
    if (!fm) return;
    sk_sp<SkTypeface> tf = fm->matchFamilyStyle("DejaVu Sans", SkFontStyle::Normal());
    if (!tf) tf = fm->matchFamilyStyle(nullptr, SkFontStyle::Normal());
    expect(tf != nullptr, "fallback system SkTypeface available for ShapedRun oracle");
    if (!tf) return;

    SkFont font(tf, 18.0f);
    SkString familySk;
    tf->getFamilyName(&familySk);
    const std::string family = familySk.isEmpty() ? "sans-serif" : std::string(familySk.c_str(), familySk.size());
    TextShapingEngine engine;
    FontFallbackCache fallback;

    // Edge cases: empty string returns nullptr; malformed UTF-8 shapes safely; Ligatures separates cache keys.
    expect(engine.shape("", font, family, SkFontStyle::Normal(), fm, fallback, TextDirection::LTR) == nullptr,
           "TextShapingEngine::shape('') returns nullptr");
    {
        const std::string badUtf8("abc\xFF\xFE\xD7\xA9\x80" "123", 11);
        const ShapedRun* badRun = engine.shape(badUtf8, font, family, SkFontStyle::Normal(), fm, fallback,
                                               TextDirection::LTR);
        expect(badRun != nullptr && std::isfinite(badRun->width()),
               "TextShapingEngine shapes malformed UTF-8 safely with finite width");
    }
    {
        const uint64_t m0 = engine.misses();
        const ShapedRun* ligOn = engine.shape("office fluffy first", font, family, SkFontStyle::Normal(), fm, fallback,
                                              TextDirection::LTR, TextShapingEngine::Ligatures::Normal);
        const uint64_t m1 = engine.misses();
        const ShapedRun* ligNoCommon = engine.shape("office fluffy first", font, family, SkFontStyle::Normal(), fm,
                                                    fallback, TextDirection::LTR, TextShapingEngine::Ligatures::NoCommon);
        const uint64_t m2 = engine.misses();
        const ShapedRun* ligOff = engine.shape("office fluffy first", font, family, SkFontStyle::Normal(), fm, fallback,
                                               TextDirection::LTR, TextShapingEngine::Ligatures::None);
        const uint64_t m3 = engine.misses();
        expect(ligOn != nullptr && ligNoCommon != nullptr && ligOff != nullptr &&
               m1 == m0 + 1 && m2 == m1 + 1 && m3 == m2 + 1,
               "Ligatures::Normal/NoCommon/None do not collide in TextShapingEngine cache");
    }

    const std::vector<std::string> texts = {
        "Hello, world!",
        "office fluffy first",
        "e\xCC\x81 a\xCC\x88 o\xCC\x82",
        "tab\tstop\there",
        "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D \xD7\xA2\xD7\x95\xD7\x9C\xD7\x9D",
        "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 \xD8\xA8\xD8\xA7\xD9\x84\xD8\xB9\xD8\xA7\xD9\x84\xD9\x85",
        "Hello \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D 123 world",
        "a(\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7[42])b",
        "\xF0\x9F\x9A\x80 hello \xF0\x9F\x8C\x8D",
    };

    const Spacing spacings[] = {
        {0.0f, 0.0f},
        {2.5f, 0.0f},
        {0.0f, 4.0f},
        {1.5f, 3.0f},
    };
    const TextDirection dirs[] = {TextDirection::LTR, TextDirection::RTL};

    for (const std::string& txt : texts) {
        for (TextDirection dir : dirs) {
            const uint64_t missesBefore = engine.misses();
            const ShapedRun* run = engine.shape(txt, font, family, SkFontStyle::Normal(), fm, fallback, dir);
            expect(run != nullptr && !run->empty(), "TextShapingEngine produced non-empty ShapedRun");
            if (!run || run->empty()) continue;

            // Shaping the exact same input again must hit the cache (no extra miss).
            const uint64_t hitsBefore = engine.hits();
            const ShapedRun* run2 = engine.shape(txt, font, family, SkFontStyle::Normal(), fm, fallback, dir);
            expect(run2 == run && engine.hits() == hitsBefore + 1 && engine.misses() <= missesBefore + 1,
                   "TextShapingEngine cache hit returns identical ShapedRun");

            const SkRect bounds = run->bounds();
            const SkRect ink = run->inkBounds();
            expect(std::isfinite(bounds.fLeft) && std::isfinite(bounds.fRight) &&
                   std::isfinite(bounds.fTop) && std::isfinite(bounds.fBottom),
                   "ShapedRun bounds finite");
            expect(std::isfinite(ink.fLeft) && std::isfinite(ink.fRight) &&
                   std::isfinite(ink.fTop) && std::isfinite(ink.fBottom),
                   "ShapedRun inkBounds finite");

            for (const Spacing& sp : spacings) {
                const float w = run->width(sp);
                expect(std::isfinite(w) && w >= -1e-3f, "ShapedRun width finite and non-negative");

                const auto clusters = run->clusterList(sp);
                expect(!clusters.empty(), "non-empty ShapedRun has >= 1 cluster");

                bool allLtr = true;
                bool allRtl = true;
                float prevX = -1e30f;
                for (const auto& c : clusters) {
                    expect(c.byteStart < c.byteEnd && c.byteEnd <= txt.size(),
                           "cluster byteStart < byteEnd <= text.size()");
                    expect(c.glyphCount >= 1, "cluster has >= 1 glyph");
                    expect(std::isfinite(c.x) && std::isfinite(c.advance), "cluster geometry finite");
                    expect(c.x + 1e-3f >= prevX, "visual cluster pen x is monotonically non-decreasing");
                    prevX = c.x;
                    if (c.rtl) allLtr = false; else allRtl = false;
                }

                // Sorted clusters form a contiguous disjoint partition of [0, txt.size()),
                // and last visual cluster end matches run->width(sp).
                {
                    std::vector<ShapedRun::ClusterInfo> byByte = clusters;
                    std::sort(byByte.begin(), byByte.end(),
                              [](const auto& a, const auto& b) { return a.byteStart < b.byteStart; });
                    expect(byByte.front().byteStart == 0 && byByte.back().byteEnd == txt.size(),
                           "clusters cover [0, text.size())");
                    for (std::size_t ci = 1; ci < byByte.size(); ++ci) {
                        expect(byByte[ci - 1].byteEnd == byByte[ci].byteStart,
                               "clusters form a contiguous disjoint byte partition");
                    }
                    const float rightEdge = clusters.back().x + clusters.back().advance;
                    expect(std::fabs(rightEdge - w) < 0.25f, "rightmost visual cluster edge matches run->width(sp)");
                }

                // Helper: verify an offset is a valid cluster boundary (start or end of its cluster).
                auto isClusterBoundary = [&](std::size_t off) -> bool {
                    if (off == 0 || off == txt.size()) return true;
                    if (off > txt.size()) return false;
                    const auto cr = run->clusterRange(off);
                    return off == cr.byteStart || off == cr.byteEnd;
                };

                // Clamping at extreme and non-finite x positions.
                const float pinf = std::numeric_limits<float>::infinity();
                const float qnan = std::numeric_limits<float>::quiet_NaN();
                const std::size_t offLo = run->xToByteOffset(-1000.0f, sp);
                const std::size_t offHi = run->xToByteOffset(w + 1000.0f, sp);
                const std::size_t offNInf = run->xToByteOffset(-pinf, sp);
                const std::size_t offPInf = run->xToByteOffset(pinf, sp);
                const std::size_t offNan = run->xToByteOffset(qnan, sp);
                expect(offLo <= txt.size() && isClusterBoundary(offLo), "xToByteOffset(-1000) valid boundary");
                expect(offHi <= txt.size() && isClusterBoundary(offHi), "xToByteOffset(w+1000) valid boundary");
                expect(offNInf == offLo, "xToByteOffset(-Inf) matches leftmost edge");
                expect(offPInf == offHi, "xToByteOffset(+Inf) matches rightmost edge");
                expect(offNan <= txt.size() && isClusterBoundary(offNan), "xToByteOffset(NaN) returns valid boundary");
                if (allLtr && !run->hasRtl()) {
                    expect(offLo == 0 && offHi == txt.size(), "pure-LTR clamps to [0, text.size()]");
                    const auto pastEnd = run->byteOffsetToX(txt.size() + 5, sp);
                    expect(std::fabs(pastEnd.primary.x - w) < 1e-2f, "pure-LTR past-end offset lands on right edge");
                } else if (allRtl) {
                    expect(offLo == txt.size() && offHi == 0, "pure-RTL clamps to [text.size(), 0]");
                    const auto pastEnd = run->byteOffsetToX(txt.size() + 5, sp);
                    expect(std::fabs(pastEnd.primary.x) < 1e-2f, "pure-RTL past-end offset lands on left edge (0)");
                }

                // Every byte offset in [0, txt.size()] produces finite caret positions & valid clusterRange.
                float prevLtrX = -1e30f;
                float prevRtlX = 1e30f;
                for (std::size_t b = 0; b <= txt.size(); ++b) {
                    const auto cr = run->clusterRange(b);
                    expect(cr.byteStart <= cr.byteEnd && cr.byteEnd <= txt.size(), "clusterRange in bounds");
                    const auto cp = run->byteOffsetToX(b, sp);
                    expect(std::isfinite(cp.primary.x), "byteOffsetToX primary.x finite");
                    expect(cp.primary.x >= -1.0f && cp.primary.x <= w + 1.0f, "primary.x within run width");
                    if (allLtr && !run->hasRtl()) {
                        expect(!cp.hasSecondary, "pure-LTR never reports hasSecondary (even with letter-spacing)");
                    } else if (allRtl) {
                        expect(!cp.hasSecondary, "pure-RTL never reports hasSecondary (even with letter-spacing)");
                    }
                    if (cp.hasSecondary) {
                        expect(std::isfinite(cp.secondary.x), "byteOffsetToX secondary.x finite");
                        expect(cp.secondary.x >= -1.0f && cp.secondary.x <= w + 1.0f, "secondary.x within run width");
                    }
                    // Interior byte of a multi-byte cluster must snap to its cluster edge.
                    if (b > cr.byteStart && b < cr.byteEnd) {
                        const auto edgePos = run->byteOffsetToX(cr.byteStart, sp);
                        expect(std::fabs(cp.primary.x - edgePos.primary.x) < 1e-3f,
                               "interior cluster byte snaps to cluster leading edge");
                    }
                    if (allLtr && !run->hasRtl()) {
                        expect(cp.primary.x + 1e-3f >= prevLtrX, "pure-LTR byteOffsetToX is monotonic");
                        prevLtrX = cp.primary.x;
                        if (isClusterBoundary(b)) {
                            const std::size_t rt = run->xToByteOffset(cp.primary.x, sp);
                            expect(isClusterBoundary(rt), "pure-LTR xToByteOffset returns valid cluster boundary");
                            const float rtX = run->byteOffsetToX(rt, sp).primary.x;
                            expect(std::fabs(rtX - cp.primary.x) < 1e-2f,
                                   "pure-LTR xToByteOffset(byteOffsetToX(b)) round-trips to same x");
                        }
                    } else if (allRtl) {
                        expect(cp.primary.x - 1e-3f <= prevRtlX, "pure-RTL byteOffsetToX is anti-monotonic");
                        prevRtlX = cp.primary.x;
                        if (b == 0) expect(std::fabs(cp.primary.x - w) < 0.25f, "pure-RTL offset 0 at right edge");
                        if (b == txt.size()) expect(std::fabs(cp.primary.x) < 0.25f, "pure-RTL end offset at left edge");
                        if (isClusterBoundary(b)) {
                            const std::size_t rt = run->xToByteOffset(cp.primary.x, sp);
                            expect(isClusterBoundary(rt), "pure-RTL xToByteOffset returns valid cluster boundary");
                            const float rtX = run->byteOffsetToX(rt, sp).primary.x;
                            expect(std::fabs(rtX - cp.primary.x) < 1e-2f,
                                   "pure-RTL xToByteOffset(byteOffsetToX(b)) round-trips to same x");
                        }
                    }
                }

                // Mixed-bidi positive check: LTR<->RTL direction boundary MUST report hasSecondary == true.
                if (dir == TextDirection::LTR && txt == "Hello \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D 123 world") {
                    const std::size_t bidiSplit = txt.find("\xD7\xA9");
                    const auto cpSplit = run->byteOffsetToX(bidiSplit, sp);
                    expect(cpSplit.hasSecondary && std::fabs(cpSplit.primary.x - cpSplit.secondary.x) > 1.0f,
                           "mixed-bidi LTR->RTL boundary sets hasSecondary with distinct primary/secondary x");
                }

                // Directional hit-testing across every cluster: t=0.25 hits visual-left, t=0.75 hits visual-right.
                for (const auto& c : clusters) {
                    for (float t : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
                        const std::size_t hit = run->xToByteOffset(c.x + c.advance * t, sp);
                        expect(hit <= txt.size() && isClusterBoundary(hit),
                               "xToByteOffset sample within cluster returns valid cluster boundary");
                    }
                    if (c.advance > 0.5f) {
                        const std::size_t expectedLeft = c.rtl ? c.byteEnd : c.byteStart;
                        const std::size_t expectedRight = c.rtl ? c.byteStart : c.byteEnd;
                        const std::size_t hitLeft = run->xToByteOffset(c.x + c.advance * 0.25f, sp);
                        const std::size_t hitRight = run->xToByteOffset(c.x + c.advance * 0.75f, sp);
                        expect(hitLeft == expectedLeft ||
                                   std::fabs(run->byteOffsetToX(hitLeft, sp).primary.x - c.x) < 1e-2f,
                               "xToByteOffset(cluster 25%) snaps to visual-left byte edge");
                        expect(hitRight == expectedRight ||
                                   std::fabs(run->byteOffsetToX(hitRight, sp).primary.x - (c.x + c.advance)) < 1e-2f,
                               "xToByteOffset(cluster 75%) snaps to visual-right byte edge");
                    }
                }
            }
        }
    }
}

}  // namespace

inline int runTextAndBidiOracle() {
    std::cout << "[text-bidi-oracle] Real bro::render::bidi (UAX#9) & TextShapingEngine/ShapedRun caret oracle"
              << std::endl;
    gFail = 0;
    checkBidiParagraphOracle();
    checkShapedRunCaretOracle();
    if (gFail == 0) {
        std::cout << "  verified UAX#9 paragraph/Rule-L2 parity (200+ sequences) & HarfBuzz ShapedRun cluster/caret invariants"
                  << std::endl;
    }
    return gFail;
}

}  // namespace bro::text_bidi_oracle
