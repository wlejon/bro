#pragma once

// ICC profiles as sources of colour: what a device's numbers look like, as sRGB.
// By a matrix and curves, by a grey curve, or by tables (lut8, lut16, lutAToB)
// of up to 15 components.

#include "gfx/paint.h"
#include "pdf/read/object.h"

#include <array>
#include <memory>
#include <string_view>
#include <vector>

namespace bro::pdf::read {

enum class Intent : uint8_t { Perceptual, Relative, Saturation, Absolute };

/// How colours that a display has none of, or that lie darker than paper can
/// be, are shown.
struct Rendering {
    Intent intent = Intent::Relative;
    bool blackPoint = true;      // the darkest of the source is black
    bool operator==(const Rendering&) const = default;
};

/// By PDF's name for it.
inline Intent intentOf(std::string_view name) {
    return name == "Perceptual" ? Intent::Perceptual : name == "Saturation" ? Intent::Saturation : name == "AbsoluteColorimetric" ? Intent::Absolute : Intent::Relative;
}

class IccProfile {
public:
    /// Null when it is not one for `components` numbers, or damaged.
    static std::shared_ptr<const IccProfile> load(Bytes file, int components);

    int components() const { return components_; }
    /// Its numbers are L*, a* and b*.
    bool isLab() const { return lab_; }
    /// So near to sRGB that its numbers are taken as they are.
    bool isSrgb() const { return srgb_; }
    /// `c` holds components() numbers from 0 to 1, or L*, a*, b* as they are.
    gfx::Color rgb(const float* c, const Rendering& how) const;

private:
    struct Curve {
        int kind = -1;                      // of 'para', or -1: a table, or as it is when that is empty
        std::array<float, 7> p{};
        std::vector<float> table;
        float operator()(float x) const;
    };
    struct Table {                          // one of A2B0, A2B1, A2B2
        int in = 0;
        bool old = false;                   // lut16, whose L* and a* are counted in another way
        std::vector<Curve> first, middle, last;
        std::array<int, 16> grid{};
        size_t samples = 0;                 // of the grid, in the file
        int bytes = 0;                      // to a sample; 0: there is no grid
        std::array<float, 12> matrix{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    };
    using Xyz = std::array<float, 3>;

    bool find(uint32_t tag, size_t& at, size_t& size) const;
    bool curve(size_t at, size_t end, Curve& out, size_t& used) const;
    bool curves(size_t at, size_t end, int count, std::vector<Curve>& out) const;
    std::shared_ptr<const Table> table(uint32_t tag) const;
    bool lookUp(const Table& t, std::array<float, 16>& v) const;
    Xyz toXyz(const float* c, Intent intent) const;
    const Table* tableFor(Intent intent) const;

    uint32_t u16(size_t at) const { return static_cast<uint32_t>(file_[at]) << 8 | file_[at + 1]; }
    uint32_t u32(size_t at) const { return u16(at) << 16 | u16(at + 2); }
    float fixed(size_t at) const { return static_cast<float>(static_cast<int32_t>(u32(at))) / 65536; }

    Bytes file_;
    int components_ = 0;
    bool lab_ = false, pcsLab_ = false, srgb_ = false;
    std::array<std::shared_ptr<const Table>, 3> tables_;   // by intent
    std::vector<Curve> tone_;                              // of a matrix profile or a grey one
    std::array<float, 9> primaries_{};                     // XYZ of red, green and blue
    Xyz white_{0.9642f, 1, 0.8249f};                       // of the paper
    std::array<float, 3> black_{};                         // the luminance of its darkest, by table
};

} // namespace bro::pdf::read
