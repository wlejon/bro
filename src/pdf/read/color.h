#pragma once

// Functions (sampled, exponential, stitched and PostScript calculator ones)
// and colour spaces, all of which come out as sRGB.

#include "pdf/read/document.h"
#include "pdf/read/icc.h"

#include <array>
#include <memory>
#include <vector>

namespace bro::pdf::read {

inline constexpr int kMostComponents = 32;

class Function {
public:
    virtual ~Function() = default;
    /// Null when there is none to be made of the object. An array of functions
    /// of one output each is one with as many.
    static std::shared_ptr<const Function> load(Document& doc, const Object& o, int depth = 0);

    int inputs() const { return static_cast<int>(domain_.size() / 2); }
    int outputs() const { return outputs_; }
    /// `in` holds inputs() numbers; `out` has room for kMostComponents.
    void operator()(const float* in, float* out) const;

protected:
    virtual void eval(const float* in, float* out) const = 0;
    std::vector<float> domain_, range_;
    int outputs_ = 0;
};
using FunctionRef = std::shared_ptr<const Function>;

class ColorSpace {
public:
    enum class Kind : uint8_t { Gray, Rgb, Cmyk, CalGray, CalRgb, Lab, Icc, Indexed, Tint, Pattern };

    /// `resources` names the ones a page made. Null when it is not a colour space.
    static std::shared_ptr<const ColorSpace> load(Document& doc, const Object& o, const Object& resources, int depth = 0);
    static std::shared_ptr<const ColorSpace> device(Kind kind);
    /// Gray, Rgb or Cmyk as the page (its Default ones) or the document (the
    /// press it is made for) says it looks.
    static std::shared_ptr<const ColorSpace> device(Document& doc, Kind kind, const Object& resources, int depth = 0);

    Kind kind = Kind::Gray;
    int components = 1;
    std::shared_ptr<const ColorSpace> base;   // of Indexed, Tint and Pattern

    /// `c` holds `components` numbers.
    gfx::Color rgb(const float* c, const Rendering& how = {}) const;
    /// Whether a mark in this colour leaves some inks alone when it overprints.
    bool leavesInks(const float* c, int mode) const;
    bool profiled() const { return profile_ != nullptr; }
    /// What a colour is before one is set.
    std::array<float, kMostComponents> initial() const;
    /// The values that samples of 0 and of all ones stand for, unless an image says otherwise.
    void decode(int bits, int component, float& low, float& high) const;

private:
    Bytes table_;             // Indexed: the base's bytes
    int last_ = 0;
    FunctionRef tint_;
    bool none_ = false;       // Separation's None: it leaves no mark
    bool all_ = false;        // Separation's All: it is in every ink
    std::shared_ptr<const IccProfile> profile_;   // of Icc, and of Cmyk where the press is known
    std::array<float, 3> white_{0.9505f, 1, 1.089f}, gamma_{1, 1, 1};
    std::array<float, 9> matrix_{1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::array<float, 4> range_{-100, 100, -100, 100};
    std::array<float, 6> labRange_{0, 100, -128, 127, -128, 127};   // of a profile of L*, a* and b*
};
using ColorSpaceRef = std::shared_ptr<const ColorSpace>;

} // namespace bro::pdf::read
