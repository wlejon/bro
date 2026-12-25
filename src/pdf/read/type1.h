#pragma once

// Type 1 font programs: their encrypted parts opened and their glyphs drawn.

#include "gfx/path.h"
#include "pdf/read/object.h"

#include <array>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::pdf::read {

class Type1 {
public:
    static std::shared_ptr<const Type1> load(const Bytes& file);

    bool has(std::string_view name) const { return glyphs_.count(std::string(name)) != 0; }
    /// In ems, y up.
    gfx::Path outline(std::string_view name) const;
    /// The names its own encoding gives the codes; empty for one that has the standard encoding.
    const std::array<std::string, 256>& encoding() const { return encoding_; }
    bool standardEncoding() const { return standard_; }

private:
    struct Run;
    bool readPrivate(const Bytes& b);
    void run(Run& r, const std::string& code, int depth) const;

    std::unordered_map<std::string, std::string> glyphs_;
    std::unordered_map<int, std::string> subrs_;
    std::array<std::string, 256> encoding_;
    bool standard_ = true;
    int skip_ = 4;   // bytes of noise before a charstring
    gfx::Matrix matrix_{0.001f, 0, 0, 0.001f, 0, 0};
};

} // namespace bro::pdf::read
