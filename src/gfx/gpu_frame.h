#pragma once

// What a DisplayList becomes on its way to the GPU: records, words, and the
// passes that draw them (gpu_compile.cpp, gpu_filter.cpp). Nothing here calls
// Vulkan.

#include "gfx/gpu.h"

#include <functional>
#include <unordered_map>

namespace bro::gfx {

/// draw.bk's Quad.
struct GpuQuad {
    uint32_t lo = 0, hi = 0;
    uint32_t kind = 0, shape = 0, stride = 0, paint = 0, clip = 0, under = 0;
    float color[4] = {};
};
static_assert(sizeof(GpuQuad) == 48);

enum class GpuStage : uint8_t { Draw, Mix, Filter, Smaller, Video };
/// How the blend unit mixes what a stage puts out. Replace is the only one the
/// Mix, Filter and Smaller stages use.
enum class GpuMix : uint8_t { Over, Under, Out, Atop, Xor, Plus, Screen, Replace, Keep, Count };

struct GpuDraw {
    GpuStage stage;
    GpuMix mix;
    const Texture* first;    // null: none is read
    const Texture* second;
    uint32_t quad, count;
};

struct GpuPass {
    // Before it: `copy` of the target put into `under`.
    TextureRef under;
    IRect copy;
    TextureRef to;
    int width = 0, height = 0;   // the part of `to` used
    Point origin;                // that part's corner in the drawing's pixels
    bool clear = false;
    std::vector<GpuDraw> draws;
};

struct GpuFrame {
    /// Hands out textures at least this large, their contents undefined.
    std::function<TextureRef(VkFormat, int width, int height)> take;
    std::function<TextureRef(const Image&, bool mipmaps)> textureOf;

    std::vector<GpuQuad> quads;
    std::vector<uint32_t> words{0};   // 0 says none
    std::vector<GpuPass> passes;
    std::vector<TextureRef> keep;

    /// A texture for part of this frame; again from give(), once every pass
    /// that reads it is in `passes`.
    TextureRef borrow(VkFormat format, int width, int height);
    void give(TextureRef t) { spare_.push_back(std::move(t)); }

    /// `list` on top of what `to` holds.
    void add(const DisplayList& list, const TextureRef& to, const IRect& only);

private:
    std::vector<TextureRef> spare_;
};

/// Pixels of a texture: `at` of the drawing's, the texture's corner at `corner`.
struct GpuPicture {
    TextureRef texture;
    int cornerX = 0, cornerY = 0;
    IRect at;
};

/// What is being drawn onto. The compiler of one list; the filters draw through
/// it too.
class GpuCompiler {
public:
    GpuCompiler(GpuFrame& frame, const DisplayList& list) : frame_(frame), list_(list) {}
    void run(const TextureRef& to, const IRect& only);

private:
    friend class GpuFilters;
    struct Target {
        TextureRef to;
        int cornerX = 0, cornerY = 0;
        IRect at;
        GpuPass pass;
        std::vector<TextureRef> read;   // to be given back when the pass is closed
    };
    struct Source {   // what fills a shape
        uint32_t paint = 0;
        float color[4] = {};
        TextureRef texture;
        bool opaque = false;
    };
    struct How {
        GpuStage stage = GpuStage::Draw;
        GpuMix mix = GpuMix::Over;
        uint32_t flags = 0;
        bool nothing = false;
        bool blank = false;   // the colour does not matter: alpha 1
    };

    Target& target() { return targets_.back(); }
    void open(const IRect& at);
    GpuPicture close();
    void flush(Target& t);
    void push(const GpuQuad& quad, const How& how, const TextureRef& texture);
    /// Where the mode needs what is there, a copy of `r` of it is made.
    How how(Blend mode, const Source& source, bool partial, const IRect& r);

    void shape(const Op& op);
    void glyphs(const Op& op);
    void mask(const Coverage& coverage, const IRect& bounds, GpuQuad quad, const How& how, const TextureRef& texture);
    void beginLayer(const Op& op);
    void endLayer(const Op& op);
    /// A picture's pixels where they are.
    void put(const GpuPicture& p, Blend mode, const IRect& r);

    const Source& source(uint32_t fill);
    Source sourceOf(const Fill& fill);
    uint32_t exactPaint(const GpuPicture& p);
    uint32_t rrectWords(const RRect& r);
    uint32_t clipWords(uint32_t clip, const IRect& r);
    uint32_t bytes(const uint8_t* at, size_t n);
    static bool setRect(GpuQuad& q, const Target& t, const IRect& r);

    void word(uint32_t v) { frame_.words.push_back(v); }
    void word(int v) { word(static_cast<uint32_t>(v)); }
    void word(float v);
    void words(const Matrix& m);
    uint32_t here() const { return static_cast<uint32_t>(frame_.words.size()); }

    GpuFrame& frame_;
    const DisplayList& list_;
    std::vector<Target> targets_;
    std::unordered_map<uint32_t, Source> sources_;
    std::unordered_map<uint32_t, uint32_t> clips_;
    std::unordered_map<const GlyphMask*, uint32_t> masks_;
};

/// runFilter (filter_run.h) as passes: `source` through `f`, for what of `all`
/// is to be drawn.
GpuPicture runFilter(GpuCompiler& on, GpuFrame& frame, const Filter& f, const GpuPicture& source, const Matrix& space,
                     const IRect& all);

} // namespace bro::gfx
