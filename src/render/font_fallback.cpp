#include "render/font_fallback.h"
#include "render/emoji.h"
#include "render/font_family.h"
#include "render/system_fonts.h"

#include <bro_hb.h>

#include <chrono>
#include <utility>

namespace bro::render {

namespace {

// Decode one UTF-8 codepoint starting at `s[i]`. Advances `i` past the
// consumed bytes. Returns the codepoint, or 0xFFFD (replacement char) for
// malformed input (advancing by one byte to make progress).
int32_t nextUtf8(std::string_view s, std::size_t& i) {
    if (i >= s.size()) return 0;
    unsigned char c = static_cast<unsigned char>(s[i]);
    int32_t cp = 0;
    int extra = 0;
    if (c < 0x80) { cp = c; extra = 0; }
    else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
    else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
    else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
    else { ++i; return 0xFFFD; }  // stray continuation byte
    ++i;
    for (int k = 0; k < extra; ++k) {
        if (i >= s.size()) return 0xFFFD;
        unsigned char cc = static_cast<unsigned char>(s[i]);
        if ((cc & 0xC0) != 0x80) return 0xFFFD;
        cp = (cp << 6) | (cc & 0x3F);
        ++i;
    }
    return cp;
}

// Byte length of the well-formed UTF-8 sequence starting at `s[i]`, or 0 if
// the bytes there are not well-formed (truncated, overlong, surrogate,
// > U+10FFFF, stray continuation). Follows RFC 3629 / the Unicode table of
// valid byte ranges.
std::size_t wellFormedUtf8SeqLen(std::string_view s, std::size_t i) {
    const auto b = [&](std::size_t k) -> unsigned {
        return static_cast<unsigned char>(s[i + k]);
    };
    const unsigned b0 = b(0);
    if (b0 < 0x80) return 1;
    const auto cont = [&](std::size_t k, unsigned lo = 0x80, unsigned hi = 0xBF) {
        return i + k < s.size() && b(k) >= lo && b(k) <= hi;
    };
    if (b0 >= 0xC2 && b0 <= 0xDF)
        return cont(1) ? 2 : 0;
    if (b0 == 0xE0)
        return cont(1, 0xA0) && cont(2) ? 3 : 0;             // no overlongs
    if ((b0 >= 0xE1 && b0 <= 0xEC) || b0 == 0xEE || b0 == 0xEF)
        return cont(1) && cont(2) ? 3 : 0;
    if (b0 == 0xED)
        return cont(1, 0x80, 0x9F) && cont(2) ? 3 : 0;       // no surrogates
    if (b0 == 0xF0)
        return cont(1, 0x90) && cont(2) && cont(3) ? 4 : 0;  // no overlongs
    if (b0 >= 0xF1 && b0 <= 0xF3)
        return cont(1) && cont(2) && cont(3) ? 4 : 0;
    if (b0 == 0xF4)
        return cont(1, 0x80, 0x8F) && cont(2) && cont(3) ? 4 : 0; // <= U+10FFFF
    return 0; // 0x80..0xC1, 0xF5..0xFF: never a lead byte
}

bool has(const gfx::FaceRef& face, int32_t cp) { return face && face->glyph(static_cast<char32_t>(cp)) != 0; }

// What has no look of its own, and is no reason to change the font: joiners,
// direction marks, variation selectors, tags.
bool isInvisible(int32_t c) {
    return (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) || c == 0xFEFF ||
           (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0xE0000 && c <= 0xE01EF);
}

bool isMark(int32_t c) {
    if (c < 0x300) return false;
    const hb_unicode_general_category_t kind =
        hb_unicode_general_category(hb_unicode_funcs_get_default(), static_cast<hb_codepoint_t>(c));
    return kind == HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK || kind == HB_UNICODE_GENERAL_CATEGORY_SPACING_MARK ||
           kind == HB_UNICODE_GENERAL_CATEGORY_ENCLOSING_MARK;
}

// Whether a face has the letter `c` with its mark as one character.
bool hasComposed(const gfx::FaceRef& face, int32_t c, int32_t mark) {
    hb_codepoint_t both = 0;
    return hb_unicode_compose(hb_unicode_funcs_get_default(), static_cast<hb_codepoint_t>(c), static_cast<hb_codepoint_t>(mark), &both) &&
           has(face, static_cast<int32_t>(both));
}

// The faces of one font's characters.
struct Chooser {
    const gfx::Font& primary;
    gfx::FontStyle style;
    FontFallbackCache& cache;

    // As the font's families and then the system have it.
    gfx::FaceRef any(int32_t cp) const {
        const gfx::FaceRef& own = primary.face;
        const uint32_t id = own->id();
        gfx::FaceRef face;
        // Not from the cache, which other lists that begin with this face share.
        const bool control = cp < 0x20 || (cp >= 0x7F && cp < 0xA0);
        if (primary.more && !control) {
            face = primary.more->faceBefore(static_cast<char32_t>(cp));
            if (!face && !has(own, cp)) face = primary.more->faceWith(static_cast<char32_t>(cp));
            if (face) return face;
        }
        if ((face = cache.lookup(id, cp))) return face;
        const bool emoji = isEmojiByDefault(cp);
        // Primary first — covers the vast majority of ASCII / CJK when
        // the primary is a full-coverage font.
        if (has(own, cp)) {
            face = own;
        } else if (emoji && has(cache.emoji(), cp)) {
            face = cache.emoji();
        } else if (auto existing = cache.findCoveringFallback(id, cp, emoji)) {
            face = std::move(existing);
        } else {
            // The family asked for lets the system stay with its style
            // (Segoe UI Symbol beside Segoe UI).
            const std::string& hint = own->family();
            const auto t0 = std::chrono::steady_clock::now();
            face = gfx::matchCharacter(hint, style, static_cast<char32_t>(cp), std::string(ideographsOf(primary.language)));
            noteFontLookup("fallback", hint.c_str(), cp,
                           std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
            if (has(face, cp)) cache.rememberFallback(id, face);
            else face = own;   // nothing installed has it: tofu
        }
        cache.store(id, cp, face);
        return face;
    }

    // In colours, if anything has it so.
    gfx::FaceRef inColor(int32_t cp) const {
        gfx::FaceRef face = any(cp);
        if (has(face, cp) && face->colored()) return face;
        if (primary.more) {
            gfx::FaceRef named = primary.more->faceWith(static_cast<char32_t>(cp));
            if (named && named->colored()) return named;
        }
        return has(cache.emoji(), cp) ? cache.emoji() : face;
    }

    // In the colour of the text, likewise.
    gfx::FaceRef inInk(int32_t cp) const {
        gfx::FaceRef face = any(cp);
        if (has(face, cp) && !face->colored()) return face;
        for (const gfx::FaceRef& symbols : cache.symbols())
            if (has(symbols, cp)) return symbols;
        return face;
    }

    gfx::FaceRef before(int32_t cp, int32_t next) const {
        // Emoji below U+203C are the keys of a telephone and two signs. (The
        // first character that takes a skin tone is U+261D.)
        const bool key = (cp >= '0' && cp <= '9') || cp == '#' || cp == '*' || cp == 0xA9 || cp == 0xAE;
        if ((next == kEmojiSelector && (key || cp >= 0x203C)) || (cp >= 0x261D && isEmojiModifier(next))) return inColor(cp);
        return next == kTextSelector ? inInk(cp) : any(cp);
    }
};

} // namespace

std::string_view ensureValidUtf8(std::string_view text, std::string& scratch) {
    std::size_t i = 0;
    while (i < text.size()) {
        std::size_t n = wellFormedUtf8SeqLen(text, i);
        if (n == 0) break;
        i += n;
    }
    if (i == text.size()) return text;  // common case: already valid

    scratch.clear();
    scratch.reserve(text.size() + 2);
    scratch.append(text, 0, i);
    while (i < text.size()) {
        std::size_t n = wellFormedUtf8SeqLen(text, i);
        if (n == 0) {
            scratch.append("\xEF\xBF\xBD");  // U+FFFD, one per offending byte
            ++i;
        } else {
            scratch.append(text, i, n);
            i += n;
        }
    }
    return scratch;
}

// -----------------------------------------------------------------------------
// FontFallbackCache
// -----------------------------------------------------------------------------

gfx::FaceRef FontFallbackCache::lookup(uint32_t primaryId, int32_t cp) const {
    auto it = map_.find(Key{primaryId, cp});
    if (it == map_.end()) return nullptr;
    return it->second;
}

void FontFallbackCache::store(uint32_t primaryId, int32_t cp, gfx::FaceRef face) {
    if (map_.size() >= 8192) map_.clear();
    map_[Key{primaryId, cp}] = std::move(face);
}

gfx::FaceRef FontFallbackCache::findCoveringFallback(uint32_t primaryId, int32_t cp, bool colored) {
    const auto covers = [&](const gfx::FaceRef& fb) { return has(fb, cp) && (colored || !fb->colored()); };
    if (auto it = fallbacksByPrimary_.find(primaryId); it != fallbacksByPrimary_.end()) {
        for (const auto& fb : it->second) {
            if (covers(fb)) return fb;
        }
    }
    for (const auto& fb : sharedFallbacks_) {
        if (covers(fb)) {
            // (Remembering it may move what `fb` refers to.)
            gfx::FaceRef found = fb;
            rememberFallback(primaryId, found);
            return found;
        }
    }
    return nullptr;
}

const gfx::FaceRef& FontFallbackCache::emoji() {
    if (std::exchange(soughtEmoji_, true)) return emoji_;
    for (const char* name : {"Segoe UI Emoji", "Apple Color Emoji", "Noto Color Emoji", "Twemoji"})
        if ((emoji_ = gfx::matchFamily(name, {}))) return emoji_;
    emoji_ = gfx::matchCharacter("emoji", {}, 0x1F600);
    if (emoji_ && !emoji_->colored()) emoji_.reset();
    return emoji_;
}

const std::vector<gfx::FaceRef>& FontFallbackCache::symbols() {
    if (std::exchange(soughtSymbols_, true)) return symbols_;
    for (const char* name : {"Segoe UI Symbol", "Zapf Dingbats", "Apple Symbols", "Noto Emoji", "Noto Sans Symbols", "Noto Sans Symbols 2",
                             "Noto Sans Symbols2", "DejaVu Sans", "Symbola"})
        if (gfx::FaceRef face = gfx::matchFamily(name, {}); face && !face->colored()) symbols_.push_back(std::move(face));
    return symbols_;
}

void FontFallbackCache::rememberFallback(uint32_t primaryId, const gfx::FaceRef& face) {
    if (!face) return;
    const uint32_t faceId = face->id();
    auto& perPrimary = fallbacksByPrimary_[primaryId];
    for (const auto& existing : perPrimary) {
        if (existing && existing->id() == faceId) return;
    }
    if (perPrimary.size() >= 64) perPrimary.erase(perPrimary.begin());
    perPrimary.push_back(face);
    for (const auto& existing : sharedFallbacks_) {
        if (existing && existing->id() == faceId) return;
    }
    if (sharedFallbacks_.size() >= 256) sharedFallbacks_.erase(sharedFallbacks_.begin());
    sharedFallbacks_.push_back(face);
}

// -----------------------------------------------------------------------------
// splitTextForFallback
// -----------------------------------------------------------------------------

std::vector<TextRun> splitTextForFallback(std::string_view utf8, const gfx::Font& primary,
                                          gfx::FontStyle primaryStyle, FontFallbackCache& cache,
                                          const SmallCapsWanted& caps) {
    std::vector<TextRun> runs;
    if (utf8.empty()) return runs;

    const gfx::FaceRef& primaryFace = primary.face;
    if (!primaryFace) return runs;
    const Chooser faces{primary, primaryStyle, cache};

    std::size_t i = 0;
    std::size_t runStart = 0;
    gfx::FaceRef runFace;

    auto flushRun = [&](std::size_t end) {
        if (end <= runStart || !runFace) return;
        gfx::Font f = primary;
        if (runFace != primaryFace) {
            f.size = primary.size / primaryFace->sizeAdjust() * runFace->sizeAdjust();
            // It may have the weight and slant that the primary was given, or lack
            // what that has. Emoji are as they are.
            const gfx::FontStyle own = runFace->style();
            const bool letters = !runFace->colored();
            f.bold = letters && primary.mayEmbolden && primaryStyle.weight >= 600 && own.weight < 600;
            f.skewX = letters && primary.mayLean && primaryStyle.italic && !own.italic ? kSyntheticSlant : 0.0f;
        }
        f.face = runFace;
        runs.push_back(TextRun{runStart, end - runStart, std::move(f)});
        runFace.reset();
    };

    while (i < utf8.size()) {
        std::size_t cpStart = i;
        int32_t cp = nextUtf8(utf8, i);
        if (cp <= 0) continue;

        if (isInvisible(cp)) {
            if (!runFace) {
                runFace = primaryFace;
                runStart = cpStart;
            }
            continue;
        }
        std::size_t ahead = i;
        const int32_t next = i < utf8.size() ? nextUtf8(utf8, ahead) : 0;
        gfx::FaceRef face = faces.before(cp, next);

        // What goes with it, as long as its face has that too.
        bool joined = false;
        for (std::size_t k = i; k < utf8.size();) {
            const int32_t c = nextUtf8(utf8, k);
            if (isInvisible(c)) {
                joined = c == kZeroWidthJoiner;
                i = k;
                continue;
            }
            const bool mark = isMark(c);
            if (!mark && !isEmojiModifier(c) && !(joined && face->colored())) break;
            if (!has(face, c) && !(mark && hasComposed(face, cp, c))) {
                if (!mark) break;
                gfx::FaceRef both = faces.any(c);
                if (!has(both, c) || !has(both, cp)) break;
                face = std::move(both);
            }
            joined = false;
            i = k;
        }
        if (caps) face = cache.smallCaps.faceFor(face, static_cast<char32_t>(cp), caps);

        if (!runFace) {
            runFace = face;
            runStart = cpStart;
        } else if (face.get() != runFace.get()) {
            flushRun(cpStart);
            runFace = face;
            runStart = cpStart;
        }
    }
    flushRun(utf8.size());
    return runs;
}

} // namespace bro::render
