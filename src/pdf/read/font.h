#pragma once

// A page's font: what the bytes of a string are, how wide, what they say and
// what they look like. Embedded programs are drawn from their own outlines
// (TrueType and CFF by HarfBuzz, which holds against hostile ones; Type 1 by
// type1.h); one that is not embedded is stood in for by an installed face.

#include "gfx/font.h"
#include "pdf/read/cmap.h"
#include "pdf/read/encoding.h"
#include "pdf/read/type1.h"

#include <array>
#include <memory>
#include <string>
#include <unordered_map>

namespace bro::pdf::read {

/// An embedded TrueType, OpenType or bare CFF program.
class Program {
public:
    static std::shared_ptr<Program> load(Bytes file);
    ~Program();
    Program(const Program&) = delete;

    bool cff() const { return cff_; }
    bool cidKeyed() const { return !cids_.empty(); }
    uint32_t glyphs() const { return glyphs_; }
    /// In ems, y up.
    gfx::Path outline(uint32_t glyph) const;
    int named(const std::string& name) const;               // -1 for none
    int ofCid(uint32_t cid) const;                          // of a CID-keyed CFF
    int ofCode(int code) const { return codes_[static_cast<size_t>(code & 255)]; }   // a CFF's own encoding; -1
    /// The glyph by the cmap for this platform and encoding, 0 for none; -1 without such a table.
    int mapped(int platform, int encoding, uint32_t code) const;
    /// The character a glyph is of, by the font's Unicode cmap.
    char32_t charOf(uint32_t glyph) const;

private:
    Program() = default;
    bool readCff(const uint8_t* data, size_t size);
    static uint32_t lookup(const uint8_t* t, size_t size, uint32_t code);

    struct Hb;   // the HarfBuzz objects
    std::unique_ptr<Hb> hb_;
    Bytes file_;
    struct Table {
        uint32_t tag;
        size_t at, size;
    };
    std::vector<Table> tables_;
    Bytes maxp_;                       // made up for a bare CFF
    bool cff_ = false;
    uint32_t glyphs_ = 0;
    gfx::Matrix matrix_{0.001f, 0, 0, 0.001f, 0, 0};
    std::unordered_map<uint32_t, int> cids_;
    std::array<int, 256> codes_{};
    mutable std::unordered_map<uint32_t, char32_t> chars_;
    mutable bool listed_ = false;
};

class Font {
public:
    /// Never null: what is wrong with a font leaves it with less to say.
    static std::shared_ptr<Font> load(Document& doc, const Object& dict);

    struct Char {
        uint32_t code = 0;
        int length = 1;         // bytes
        float width = 0;        // ems, along the line (down it, for vertical text)
        gfx::Point origin;      // where a vertical glyph's own origin is from the line's, in ems
        bool space = false;     // the one-byte code 32, which word spacing widens
    };
    /// The next of a string's characters.
    Char next(const std::string& s, size_t& at) const;
    std::u32string text(const Char& c) const;
    /// In ems, y up. Empty for Type 3 fonts.
    const gfx::Path& outline(const Char& c);

    bool vertical() const { return vertical_; }
    bool type3() const { return type3_; }
    const std::string& name() const { return name_; }   // without a subset's prefix
    bool bold() const { return bold_; }
    bool italic() const { return italic_; }
    float ascent() const { return ascent_; }            // ems
    float descent() const { return descent_; }          // ems, below 0
    bool embedded() const { return program_ || type1_ || type3_; }

    // Type 3: a glyph is a content stream.
    const Object& glyphStream(uint32_t code) const;
    const gfx::Matrix& glyphMatrix() const { return glyphMatrix_; }
    const Object& resources() const { return resources_; }

private:
    void readDescriptor(Document& doc, const Object& d);
    void readSimple(Document& doc, const Object& dict);
    void readComposite(Document& doc, const Object& dict);
    void substitute(const std::string& asked);
    int glyphOf(const Char& c) const;
    gfx::Path make(const Char& c) const;
    char32_t charOfCode(uint32_t code) const;

    std::string name_;
    bool type3_ = false, composite_ = false, vertical_ = false, symbolic_ = false, bold_ = false, italic_ = false, fixed_ = false, serif_ = false;
    float ascent_ = 0.8f, descent_ = -0.2f;

    std::array<float, 256> widths_{};
    std::array<std::string, 256> names_;       // of the glyphs, where an encoding says
    std::array<char32_t, 256> chars_{};
    bool encoded_ = false;                     // the dictionary has an encoding
    std::shared_ptr<const CMap> toUnicode_, codes_;

    std::unordered_map<uint32_t, float> cidWidths_;
    std::unordered_map<uint32_t, std::array<float, 3>> cidVertical_;   // advance, then the origin
    float cidWidth_ = 1, verticalOrigin_ = 0.88f, verticalAdvance_ = -1;
    Bytes cidToGid_;
    bool cidIdentity_ = true;

    std::shared_ptr<Program> program_;
    std::shared_ptr<const Type1> type1_;
    gfx::FaceRef face_;                        // the stand-in
    gfx::FontStyle style_;
    std::string family_;

    std::array<Object, 256> streams_;
    gfx::Matrix glyphMatrix_{0.001f, 0, 0, 0.001f, 0, 0};
    Object resources_;

    std::unordered_map<uint64_t, gfx::Path> outlines_;
};

} // namespace bro::pdf::read
