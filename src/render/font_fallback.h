#pragma once

// -----------------------------------------------------------------------------
// Per-glyph font fallback.
//
// Text is drawn with one gfx::Font, chosen by CSS family. Where its face lacks
// a character (&#x2B1A; in plain Arial) it would draw .notdef, a tofu square.
// This splits a UTF-8 string into runs whose characters one face each has,
// asking the system (gfx::matchCharacter) for faces with what is missing.
//
// Whoever draws text owns a FontFallbackCache (character → face), keyed by the
// primary face, so repeated draws don't ask the system again.
// -----------------------------------------------------------------------------

#include "gfx/font.h"
#include "render/small_caps.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::render {

struct TextRun {
    std::size_t start;   // byte offset into original UTF-8 string
    std::size_t length;  // byte length of this run
    gfx::Font font;      // the primary with the face that covers this run
};

/// Cache of per-codepoint fallback typefaces. Keyed by (primary typeface ID,
/// codepoint). The stored typeface may be the primary itself (meaning the
/// primary covers that codepoint — no fallback needed). Populated lazily by
/// splitTextForFallback; owned by the renderer so it survives between frames.
class FontFallbackCache {
public:
    /// Look up the typeface to use for `cp` when the primary is `primaryId`.
    /// Returns nullptr if not cached yet.
    gfx::FaceRef lookup(uint32_t primaryId, int32_t cp) const;

    /// Remember that `face` should be used for `cp` under `primaryId`.
    void store(uint32_t primaryId, int32_t cp, gfx::FaceRef face);

    /// Check already-resolved fallback typefaces for one that covers `cp`, one
    /// of colours only if `colored`.
    gfx::FaceRef findCoveringFallback(uint32_t primaryId, int32_t cp, bool colored);

    /// The system's emoji, and its symbols in the text's colour; null where it
    /// has none.
    const gfx::FaceRef& emoji();
    const std::vector<gfx::FaceRef>& symbols();

    /// Record a newly-resolved fallback typeface for reuse across codepoints.
    void rememberFallback(uint32_t primaryId, const gfx::FaceRef& face);

    /// Drop everything. Call when fonts are released.
    void clear() {
        map_.clear();
        fallbacksByPrimary_.clear();
        sharedFallbacks_.clear();
        smallCaps.clear();
    }

    SmallCaps smallCaps;

private:
    struct Key {
        uint32_t primaryId;
        int32_t  cp;
        bool operator==(const Key& o) const noexcept {
            return primaryId == o.primaryId && cp == o.cp;
        }
    };
    struct KeyHash {
        std::size_t operator()(const Key& k) const noexcept {
            return std::hash<uint64_t>{}(
                (static_cast<uint64_t>(k.primaryId) << 32) ^
                static_cast<uint64_t>(static_cast<uint32_t>(k.cp)));
        }
    };
    std::unordered_map<Key, gfx::FaceRef, KeyHash> map_;
    std::unordered_map<uint32_t, std::vector<gfx::FaceRef>> fallbacksByPrimary_;
    std::vector<gfx::FaceRef> sharedFallbacks_;
    gfx::FaceRef emoji_;
    std::vector<gfx::FaceRef> symbols_;
    bool soughtEmoji_ = false, soughtSymbols_ = false;
};

/// Split `utf8` into runs of characters one face has: `primary`'s own, one of
/// those the page names after it (Font::more), then the system's, for an
/// ideograph as Font::language writes it. A character's marks, joiners and
/// variation selectors stay in its face; one that U+FE0F or a skin tone follows
/// is an emoji in colours, one that U+FE0E follows is not. Each run's
/// font is `primary` with the face changed, and the size as that face adjusts
/// it; letters `caps` wants small get one of their capitals. `cache` is filled
/// as they are found.
///
/// Returns an empty vector for empty input. Malformed UTF-8 sequences are
/// consumed byte-by-byte with replacement character semantics (no throw).
std::vector<TextRun> splitTextForFallback(std::string_view utf8, const gfx::Font& primary,
                                          gfx::FontStyle primaryStyle, FontFallbackCache& cache,
                                          const SmallCapsWanted& caps = {});

/// `text` as valid UTF-8, which everything that shapes or measures relies on.
/// Every text entry point passes its input through this first.
///
/// Valid input is returned as-is (no copy). Invalid input — truncated or
/// overlong sequences, stray continuation bytes, surrogate encodings (WTF-8
/// lone surrogates from JS strings), codepoints above U+10FFFF — is copied
/// into `scratch` with each offending sequence replaced by U+FFFD, and a view
/// of `scratch` is returned. `scratch` must outlive the returned view.
std::string_view ensureValidUtf8(std::string_view text, std::string& scratch);

} // namespace bro::render
