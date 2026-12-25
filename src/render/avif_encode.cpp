#include "render/avif_encode.h"

#include "render/av1_still_encode.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <string_view>

namespace bro::render {

namespace {

// Boxes, each closed by writing its size where it began.
class Boxes {
public:
    std::vector<uint8_t> bytes;

    void u8(uint32_t v) { bytes.push_back(uint8_t(v)); }
    void u16(uint32_t v) {
        u8(v >> 8);
        u8(v);
    }
    void u32(uint32_t v) {
        u16(v >> 16);
        u16(v);
    }
    void text(std::string_view s) { bytes.insert(bytes.end(), s.begin(), s.end()); }
    std::size_t open(std::string_view type) {
        const std::size_t at = bytes.size();
        u32(0);
        text(type);
        return at;
    }
    std::size_t openFull(std::string_view type, uint32_t version) {
        const std::size_t at = open(type);
        u32(version << 24);
        return at;
    }
    void close(std::size_t at) { patch(at, uint32_t(bytes.size() - at)); }
    void patch(std::size_t at, uint32_t v) {
        for (int i = 0; i < 4; ++i) bytes[at + std::size_t(i)] = uint8_t(v >> (24 - 8 * i));
    }
};

uint16_t codeOf(float v, int top) { return uint16_t(std::clamp(int(v + 0.5f), 0, top)); }

void toRgbPlanes(const uint8_t* rgba, int stride, av1::Still& s) {
    const int top = (1 << s.bitDepth) - 1;
    const std::size_t count = std::size_t(s.width) * std::size_t(s.height);
    for (auto& p : s.planes) p.resize(count);
    std::size_t at = 0;
    for (int y = 0; y < s.height; ++y) {
        const uint8_t* px = rgba + std::ptrdiff_t(y) * stride;
        for (int x = 0; x < s.width; ++x, px += 4, ++at) {
            s.planes[0][at] = uint16_t((px[1] * top + 127) / 255);
            s.planes[1][at] = uint16_t((px[2] * top + 127) / 255);
            s.planes[2][at] = uint16_t((px[0] * top + 127) / 255);
        }
    }
}

// BT.601, full range.
void toYuvPlanes(const uint8_t* rgba, int stride, av1::Still& s) {
    const int top = (1 << s.bitDepth) - 1;
    const float scale = float(top) / 255;
    const float middle = float(1 << (s.bitDepth - 1));
    const int w = s.width, h = s.height;
    s.planes[0].resize(std::size_t(w) * std::size_t(h));
    std::size_t at = 0;
    for (int y = 0; y < h; ++y) {
        const uint8_t* px = rgba + std::ptrdiff_t(y) * stride;
        for (int x = 0; x < w; ++x, px += 4, ++at)
            s.planes[0][at] = codeOf((0.299f * px[0] + 0.587f * px[1] + 0.114f * px[2]) * scale, top);
    }
    const int step = s.halved ? 2 : 1;
    const int cw = (w + step - 1) / step, ch = (h + step - 1) / step;
    s.planes[1].resize(std::size_t(cw) * std::size_t(ch));
    s.planes[2].resize(std::size_t(cw) * std::size_t(ch));
    at = 0;
    for (int y = 0; y < ch; ++y) {
        for (int x = 0; x < cw; ++x, ++at) {
            int sum[3] = {0, 0, 0};
            for (int j = 0; j < step; ++j) {
                const uint8_t* row = rgba + std::ptrdiff_t(std::min(y * step + j, h - 1)) * stride;
                for (int i = 0; i < step; ++i) {
                    const uint8_t* px = row + std::ptrdiff_t(std::min(x * step + i, w - 1)) * 4;
                    for (int c = 0; c < 3; ++c) sum[c] += px[c];
                }
            }
            const float part = scale / float(step * step);
            const float r = float(sum[0]) * part, g = float(sum[1]) * part, b = float(sum[2]) * part;
            const float luma = 0.299f * r + 0.587f * g + 0.114f * b;
            s.planes[1][at] = codeOf((b - luma) / 1.772f + middle, top);
            s.planes[2][at] = codeOf((r - luma) / 1.402f + middle, top);
        }
    }
}

bool toAlphaPlane(const uint8_t* rgba, int stride, av1::Still& s) {
    const int top = (1 << s.bitDepth) - 1;
    s.planes[0].resize(std::size_t(s.width) * std::size_t(s.height));
    bool any = false;
    std::size_t at = 0;
    for (int y = 0; y < s.height; ++y) {
        const uint8_t* px = rgba + std::ptrdiff_t(y) * stride;
        for (int x = 0; x < s.width; ++x, px += 4, ++at) {
            any = any || px[3] != 255;
            s.planes[0][at] = uint16_t((px[3] * top + 127) / 255);
        }
    }
    return any;
}

void putPixi(Boxes& b, int channels, int depth) {
    const std::size_t box = b.openFull("pixi", 0);
    b.u8(uint32_t(channels));
    for (int i = 0; i < channels; ++i) b.u8(uint32_t(depth));
    b.close(box);
}

void putConfig(Boxes& b, const av1::CodedStill& still) {
    const std::size_t box = b.open("av1C");
    b.bytes.insert(b.bytes.end(), still.config, still.config + 4);
    b.close(box);
}

void putItem(Boxes& b, uint32_t id, std::string_view name) {
    const std::size_t box = b.openFull("infe", 2);
    b.u16(id);
    b.u16(0);
    b.text("av01");
    b.text(name);
    b.u8(0);
    b.close(box);
}

std::vector<uint8_t> fileOf(const av1::Still& picture, const av1::CodedStill& color, const av1::CodedStill* alpha) {
    Boxes b;
    const std::size_t ftyp = b.open("ftyp");
    b.text("avif");
    b.u32(0);
    b.text("avifmif1miaf");
    b.text(picture.halved ? "MA1B" : "MA1A");
    b.close(ftyp);

    const std::size_t meta = b.openFull("meta", 0);
    const std::size_t hdlr = b.openFull("hdlr", 0);
    b.u32(0);
    b.text("pict");
    for (int i = 0; i < 3; ++i) b.u32(0);
    b.u8(0);
    b.close(hdlr);

    const std::size_t pitm = b.openFull("pitm", 0);
    b.u16(1);
    b.close(pitm);

    const uint32_t items = alpha ? 2 : 1;
    std::size_t offsets[2] = {};
    const std::size_t iloc = b.openFull("iloc", 0);
    b.u8(0x44);   // offsets and lengths in four bytes
    b.u8(0);
    b.u16(items);
    for (uint32_t i = 0; i < items; ++i) {
        b.u16(i + 1);
        b.u16(0);
        b.u16(1);
        offsets[i] = b.bytes.size();
        b.u32(0);
        b.u32(uint32_t((i ? alpha->obus : color.obus).size()));
    }
    b.close(iloc);

    const std::size_t iinf = b.openFull("iinf", 0);
    b.u16(items);
    putItem(b, 1, "Color");
    if (alpha) putItem(b, 2, "Alpha");
    b.close(iinf);

    if (alpha) {
        const std::size_t iref = b.openFull("iref", 0);
        const std::size_t auxl = b.open("auxl");
        b.u16(2);
        b.u16(1);
        b.u16(1);
        b.close(auxl);
        b.close(iref);
    }

    const std::size_t iprp = b.open("iprp");
    const std::size_t ipco = b.open("ipco");
    const std::size_t ispe = b.openFull("ispe", 0);            // 1
    b.u32(uint32_t(picture.width));
    b.u32(uint32_t(picture.height));
    b.close(ispe);
    putPixi(b, 3, picture.bitDepth);                           // 2
    putConfig(b, color);                                       // 3
    const std::size_t colr = b.open("colr");                   // 4
    b.text("nclx");
    b.u16(uint32_t(picture.primaries));
    b.u16(uint32_t(picture.transfer));
    b.u16(uint32_t(picture.matrix));
    b.u8(picture.fullRange ? 0x80 : 0);
    b.close(colr);
    if (alpha) {
        putPixi(b, 1, picture.bitDepth);                       // 5
        putConfig(b, *alpha);                                  // 6
        const std::size_t auxc = b.openFull("auxC", 0);        // 7
        b.text("urn:mpeg:mpegB:cicp:systems:auxiliary:alpha");
        b.u8(0);
        b.close(auxc);
    }
    b.close(ipco);
    // Which properties are whose; the high bit: a reader has to know it.
    const std::size_t ipma = b.openFull("ipma", 0);
    b.u32(items);
    b.u16(1);
    b.u8(4);
    for (uint32_t p : {1u, 2u, 0x83u, 4u}) b.u8(p);
    if (alpha) {
        b.u16(2);
        b.u8(4);
        for (uint32_t p : {1u, 5u, 0x86u, 7u}) b.u8(p);
    }
    b.close(ipma);
    b.close(iprp);
    b.close(meta);

    const std::size_t mdat = b.open("mdat");
    b.patch(offsets[0], uint32_t(b.bytes.size()));
    b.bytes.insert(b.bytes.end(), color.obus.begin(), color.obus.end());
    if (alpha) {
        b.patch(offsets[1], uint32_t(b.bytes.size()));
        b.bytes.insert(b.bytes.end(), alpha->obus.begin(), alpha->obus.end());
    }
    b.close(mdat);
    return std::move(b.bytes);
}

}  // namespace

bool encodeAvif(const uint8_t* rgba, int width, int height, int stride, const AvifOptions& options,
                std::vector<uint8_t>& out, std::string* why) {
    out.clear();
    if (!rgba || width < 1 || height < 1 || stride < width * 4) {
        if (why) *why = "there are no pixels to encode";
        return false;
    }
    const int coarseness = 100 - std::clamp(options.quality, 0, 100);
    const int qIndex = options.lossless ? 0 : std::clamp((coarseness * 255 + 50) / 100, 1, 255);

    av1::Still color;
    color.width = width;
    color.height = height;
    color.bitDepth = options.depth;
    color.qIndex = qIndex;
    if (options.depth != 8 && options.depth != 10) {
        if (why) *why = "AVIF is written with 8 or 10 bits a sample";
        return false;
    }
    if (options.lossless) {
        color.matrix = 0;   // G, B and R as they are
        toRgbPlanes(rgba, stride, color);
    } else {
        color.halved = !options.fullChroma;
        toYuvPlanes(rgba, stride, color);
    }
    av1::Still alpha;
    alpha.width = width;
    alpha.height = height;
    alpha.bitDepth = options.depth;
    alpha.mono = true;
    // An error in coverage shows more than one in colour.
    alpha.qIndex = options.lossless ? 0 : std::max(1, qIndex / 2);
    const bool clear = toAlphaPlane(rgba, stride, alpha);

    av1::CodedStill codedColor, codedAlpha;
    if (!av1::encodeStill(color, codedColor, why)) return false;
    if (clear && !av1::encodeStill(alpha, codedAlpha, why)) return false;
    out = fileOf(color, codedColor, clear ? &codedAlpha : nullptr);
    return true;
}

}  // namespace bro::render
