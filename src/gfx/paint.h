#pragma once

// What shapes are filled with: colours, gradients and images, and how the
// result is mixed with what is there.
//
// Colours are sRGB, encoded, as CSS writes them; numbers outside 0..1 name what
// lies outside it. They are mixed as they are, in the numbers of what is drawn
// on (gfx/color_space.h).

#include "gfx/color_space.h"
#include "gfx/path.h"
#include "util/device_picture.h"
#include "util/yuv_to_rgb.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

namespace bro::gfx {

struct Color {
    float r = 0, g = 0, b = 0, a = 1;   // not multiplied by a
    bool operator==(const Color&) const = default;
    static Color rgba8(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
        return {r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f};
    }
    Color premultiplied() const { return {r * a, g * a, b * a, a}; }
    Color withAlpha(float k) const { return {r, g, b, a * k}; }
};

/// Porter and Duff's, then the blend modes of CSS Compositing 1.
enum class Blend : uint8_t {
    Clear, Src, Dst, SrcOver, DstOver, SrcIn, DstIn, SrcOut, DstOut, SrcATop, DstATop, Xor, Plus,
    Screen, Overlay, Darken, Lighten, ColorDodge, ColorBurn, HardLight, SoftLight, Difference, Exclusion, Multiply,
    Hue, Saturation, Color, Luminosity,
};

/// Beyond an image's edge or a gradient's ends: nothing, the edge's colour
/// carried on, over again, or back and forth.
enum class Tile : uint8_t { None, Clamp, Repeat, Mirror };

struct Sampling {
    enum class Filter : uint8_t { Nearest, Linear, Cubic };   // Cubic: Mitchell and Netravali's, B = C = 1/3
    Filter filter = Filter::Linear;
    bool mipmaps = false;   // where it is drawn smaller than it is
    bool operator==(const Sampling&) const = default;
};

class Texture;   // an image on the GPU (gfx/gpu.h)

/// A picture that does not change: its pixels, or a texture of the GPU's, or both.
class Image {
public:
    /// RGBA8, rows packed, its colours multiplied by alpha or not as
    /// `premultiplied` says; `owner` keeps them. `id` is for pixels that are
    /// wrapped more than once: newId()'s, the same each time.
    static std::shared_ptr<const Image> wrap(const uint8_t* rgba, int width, int height, bool premultiplied,
                                             std::shared_ptr<const void> owner, uint64_t id = 0, Space space = Space::Srgb);
    static std::shared_ptr<const Image> copy(const uint8_t* rgba, int width, int height, size_t stride,
                                             bool premultiplied, Space space = Space::Srgb);
    /// Half floats, colours multiplied by alpha, rows packed.
    static std::shared_ptr<const Image> wide(const uint16_t* rgba, int width, int height, Space space,
                                             std::shared_ptr<const void> owner);
    /// A video's frame: Y at full size, then U and V at half (rounded up), rows
    /// packed; `colour` says what they mean.
    static std::shared_ptr<const Image> video(const uint8_t* i420, int width, int height, const util::YuvColour& colour,
                                              std::shared_ptr<const void> owner);
    /// A video's frame that is on the GPU: drawn from there, and brought back
    /// only for its pixels().
    static std::shared_ptr<const Image> video(std::shared_ptr<const util::DevicePicture> picture);
    static std::shared_ptr<const Image> of(std::shared_ptr<const Texture> texture, int width, int height,
                                           PixelFormat format = {});

    int width() const { return width_; }
    int height() const { return height_; }
    /// Of these pixels alone, in this process.
    uint64_t id() const { return id_; }
    static uint64_t newId();
    /// What pixels(), halves() or the texture are of.
    PixelFormat format() const { return format_; }
    /// Null for one that is only on the GPU. A video's are worked out when
    /// first asked for, which takes a while, and so are those of one with
    /// halves(), as sRGB's nearest.
    const uint8_t* pixels() const { return i420_ || device_ || halves_ ? converted() : pixels_; }
    /// Of a wide one that is not only on the GPU.
    const uint16_t* halves() const { return halves_; }
    const uint8_t* i420() const { return i420_; }
    const std::shared_ptr<const util::DevicePicture>& device() const { return device_; }
    const util::YuvColour& colour() const { return colour_; }   // of i420() or device()
    bool premultiplied() const { return premultiplied_; }
    const std::shared_ptr<const Texture>& texture() const { return texture_; }
    const std::shared_ptr<const void>& owner() const { return owner_; }

    /// More than this a side is drawn in parts: no GPU has larger textures.
    static constexpr int kMostSide = 16384;
    static constexpr int kPartSide = 8192;
    /// Its pixels in this rectangle, the same image each time it is asked for.
    /// Null where it has no pixels().
    std::shared_ptr<const Image> part(int x, int y, int width, int height) const;

private:
    Image() = default;
    const uint8_t* converted() const;
    uint64_t id_ = 0;
    int width_ = 0, height_ = 0;
    bool premultiplied_ = true;
    PixelFormat format_;
    const uint16_t* halves_ = nullptr;
    const uint8_t* pixels_ = nullptr;
    const uint8_t* i420_ = nullptr;
    std::shared_ptr<const util::DevicePicture> device_;
    util::YuvColour colour_;
    mutable std::once_flag once_;
    mutable std::unique_ptr<uint8_t[]> rgba_;
    std::shared_ptr<const void> owner_;
    std::shared_ptr<const Texture> texture_;
    struct Part { int x, y, width, height; std::shared_ptr<const Image> image; };
    mutable std::mutex partsMutex_;
    mutable std::vector<Part> parts_;
};
using ImageRef = std::shared_ptr<const Image>;

/// RGBA8 colours multiplied by alpha, and divided by it again: what is divided
/// and then multiplied comes back as it was.
void premultiply(const uint8_t* from, uint8_t* to, size_t pixels);
void unpremultiply(const uint8_t* from, uint8_t* to, size_t pixels);

struct GradientStop {
    float at;
    Color color;
};

/// A colour for every point. Immutable once shared.
struct Shader {
    enum class Kind : uint8_t { Linear, Radial, Sweep, Image };
    Kind kind = Kind::Linear;
    Matrix local;   // from its own space to that of what it fills

    // Linear: from p0 to p1. Radial: from the circle (p0, r0) to (p1, r1).
    // Sweep: about p0, from the turn t0 to t1 (clockwise from the right, 1 a
    // whole one).
    Point p0, p1;
    float r0 = 0, r1 = 0;
    float t0 = 0, t1 = 1;
    Tile tile = Tile::Clamp;
    std::vector<GradientStop> stops;   // in order; mixed with their alpha multiplied in, unless
    bool straightMix = false;

    // Image: its pixels in its own space.
    ImageRef image;
    Tile tileX = Tile::Clamp, tileY = Tile::Clamp;
    Sampling sampling;
    std::optional<Rect> within;   // samples nothing outside this part of it

    static std::shared_ptr<const Shader> linear(Point p0, Point p1, std::vector<GradientStop> stops,
                                                Tile tile = Tile::Clamp, const Matrix& local = {});
    static std::shared_ptr<const Shader> radial(Point c0, float r0, Point c1, float r1, std::vector<GradientStop> stops,
                                                Tile tile = Tile::Clamp, const Matrix& local = {});
    static std::shared_ptr<const Shader> sweep(Point c, float t0, float t1, std::vector<GradientStop> stops,
                                               Tile tile = Tile::Clamp, const Matrix& local = {});
    static std::shared_ptr<const Shader> picture(ImageRef image, Tile x, Tile y, Sampling sampling,
                                                 const Matrix& local = {});
};
using ShaderRef = std::shared_ptr<const Shader>;

struct Paint {
    Color color;        // with a shader, only its alpha counts
    ShaderRef shader;
    Blend blend = Blend::SrcOver;
    std::optional<Stroke> stroke;   // of width 0: one pixel wide whatever the scale
    float blur = 0;     // the shape's edge softened: a Gaussian of this deviation, in its own units
    bool smooth = true; // edges mixed by how much of a pixel they cover, or on whole pixels
};

} // namespace bro::gfx
