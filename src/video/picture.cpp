#include "video/picture.h"

#include "video/rgba_to_yuv.h"

#include <algorithm>
#include <cstring>

namespace bro::video {

namespace {

/// `from` at another size, each pixel between the four nearest it.
std::vector<uint8_t> resized(const std::vector<uint8_t>& from, int fw, int fh, int tw, int th) {
    std::vector<uint8_t> to(static_cast<size_t>(tw) * th * 4);
    std::vector<int> x0(tw), x1(tw), fx(tw);
    const auto place = [](int i, int size, int source, int& a, int& b, int& f) {
        const double at = std::clamp((i + 0.5) * source / size - 0.5, 0.0, static_cast<double>(source - 1));
        a = static_cast<int>(at);
        b = std::min(a + 1, source - 1);
        f = static_cast<int>((at - a) * 256.0);
    };
    for (int x = 0; x < tw; ++x) place(x, tw, fw, x0[x], x1[x], fx[x]);
    for (int y = 0; y < th; ++y) {
        int y0 = 0, y1 = 0, fy = 0;
        place(y, th, fh, y0, y1, fy);
        const uint8_t* a = from.data() + static_cast<size_t>(y0) * fw * 4;
        const uint8_t* b = from.data() + static_cast<size_t>(y1) * fw * 4;
        uint8_t* d = to.data() + static_cast<size_t>(y) * tw * 4;
        for (int x = 0; x < tw; ++x, d += 4)
            for (int c = 0; c < 4; ++c) {
                const int top = a[x0[x] * 4 + c] * (256 - fx[x]) + a[x1[x] * 4 + c] * fx[x];
                const int low = b[x0[x] * 4 + c] * (256 - fx[x]) + b[x1[x] * 4 + c] * fx[x];
                d[c] = static_cast<uint8_t>((top * (256 - fy) + low * fy + 32768) >> 16);
            }
    }
    return to;
}

/// With an odd side made even by its last row or column again.
std::vector<uint8_t> evened(const std::vector<uint8_t>& from, int w, int h, int ew, int eh) {
    std::vector<uint8_t> to(static_cast<size_t>(ew) * eh * 4);
    for (int y = 0; y < eh; ++y) {
        const uint8_t* s = from.data() + static_cast<size_t>(std::min(y, h - 1)) * w * 4;
        uint8_t* d = to.data() + static_cast<size_t>(y) * ew * 4;
        std::memcpy(d, s, static_cast<size_t>(w) * 4);
        if (ew > w) std::memcpy(d + static_cast<size_t>(w) * 4, s + static_cast<size_t>(w - 1) * 4, 4);
    }
    return to;
}

} // namespace

int picturePlanes(PictureFormat format, int width, int height, PicturePlane out[4], int depth) {
    if (pictureIsRgb(format)) {
        out[0] = {0, width * 4, height, 4, 0, 0};
        return 1;
    }
    if (format == PictureFormat::NV12) {
        const int cw = (width + 1) / 2, ch = (height + 1) / 2;
        out[0] = {0, width, height, 1, 0, 0};
        out[1] = {static_cast<size_t>(width) * height, cw * 2, ch, 2, 1, 1};
        return 2;
    }
    const int across = format == PictureFormat::I444 || format == PictureFormat::I444A ? 0 : 1;
    const int down = format == PictureFormat::I420 || format == PictureFormat::I420A ? 1 : 0;
    const int sample = depth > 8 ? 2 : 1;
    const int cw = (width + across) >> across, ch = (height + down) >> down;
    const size_t luma = static_cast<size_t>(width) * height * sample, chroma = static_cast<size_t>(cw) * ch * sample;
    out[0] = {0, width * sample, height, sample, 0, 0};
    out[1] = {luma, cw * sample, ch, sample, across, down};
    out[2] = {luma + chroma, cw * sample, ch, sample, across, down};
    if (!pictureHasAlpha(format)) return 3;
    out[3] = {luma + 2 * chroma, width * sample, height, sample, 0, 0};
    return 4;
}

size_t pictureBytes(PictureFormat format, int width, int height, int depth) {
    PicturePlane planes[4];
    const int n = picturePlanes(format, width, height, planes, depth);
    const PicturePlane& last = planes[n - 1];
    return last.offset + static_cast<size_t>(last.rowBytes) * last.rows;
}

bool pictureIsRgb(PictureFormat format) {
    return format == PictureFormat::RGBA || format == PictureFormat::RGBX || format == PictureFormat::BGRA ||
           format == PictureFormat::BGRX;
}

bool pictureHasAlpha(PictureFormat format) {
    return format == PictureFormat::RGBA || format == PictureFormat::BGRA || format == PictureFormat::I420A ||
           format == PictureFormat::I422A || format == PictureFormat::I444A;
}

util::YuvColour encodedColour() {
    util::YuvColour c;
    c.matrix = util::YuvColour::Matrix::Bt709;
    return c;
}

std::vector<uint8_t> pictureRgba(const Picture& p) {
    const int depth = p.colour.depth;
    if (p.width <= 0 || p.height <= 0 || p.bytes.size() < pictureBytes(p.format, p.width, p.height, depth)) return {};
    if (p.format == PictureFormat::RGBA) return p.bytes;

    const size_t pixels = static_cast<size_t>(p.width) * p.height;
    std::vector<uint8_t> rgba(pixels * 4);
    if (pictureIsRgb(p.format)) {
        const bool swapped = p.format != PictureFormat::RGBX, opaque = p.format != PictureFormat::BGRA;
        for (size_t i = 0; i < pixels; ++i) {
            const uint8_t* s = p.bytes.data() + i * 4;
            uint8_t* d = rgba.data() + i * 4;
            d[0] = swapped ? s[2] : s[0];
            d[1] = s[1];
            d[2] = swapped ? s[0] : s[2];
            d[3] = opaque ? 255 : s[3];
        }
        return rgba;
    }

    PicturePlane planes[4];
    const int n = picturePlanes(p.format, p.width, p.height, planes, depth);
    const uint8_t* y = p.bytes.data();
    const uint8_t* u = nullptr;
    const uint8_t* v = nullptr;
    const int cw = (p.width + 1) / 2, ch = (p.height + 1) / 2;
    int strideC = planes[1].rowBytes;
    std::vector<uint8_t> apart;
    if (p.format == PictureFormat::NV12) {
        const size_t chroma = static_cast<size_t>(cw) * ch;
        apart.resize(chroma * 2);
        const uint8_t* uv = p.bytes.data() + planes[1].offset;
        for (size_t i = 0; i < chroma; ++i) {
            apart[i] = uv[2 * i];
            apart[chroma + i] = uv[2 * i + 1];
        }
        u = apart.data();
        v = apart.data() + chroma;
        strideC = cw;
    } else {
        u = p.bytes.data() + planes[1].offset;
        v = p.bytes.data() + planes[2].offset;
    }
    util::yuvToRgba(y, u, v, planes[0].rowBytes, strideC, strideC, p.width, p.height, planes[1].acrossShift,
                    planes[1].downShift, rgba.data(), p.width * 4, p.colour);
    if (n == 4) {
        const uint8_t* a = p.bytes.data() + planes[3].offset;
        for (size_t i = 0; i < pixels; ++i) {
            if (depth <= 8) {
                rgba[i * 4 + 3] = a[i];
            } else {
                uint16_t deep = 0;
                std::memcpy(&deep, a + 2 * i, 2);
                rgba[i * 4 + 3] = static_cast<uint8_t>(std::min(deep >> (depth - 8), 255));
            }
        }
    }
    return rgba;
}

bool encoderPlanes(const Picture& p, int width, int height, EncoderPlanes& out) {
    if (width <= 0 || height <= 0 || p.width <= 0 || p.height <= 0) return false;
    if (p.bytes.size() < pictureBytes(p.format, p.width, p.height, p.colour.depth)) return false;
    out.width = width;
    out.height = height;

    const bool sameSize = p.width == width && p.height == height;
    if (sameSize && (p.format == PictureFormat::I420 || p.format == PictureFormat::NV12) && p.colour == encodedColour()) {
        const int cw = (width + 1) / 2, ch = (height + 1) / 2;
        const size_t luma = static_cast<size_t>(width) * height, chroma = static_cast<size_t>(cw) * ch;
        out.strideY = width;
        out.strideC = cw;
        out.uAt = luma;
        out.vAt = luma + chroma;
        if (p.format == PictureFormat::I420) {
            out.bytes = p.bytes;
            return true;
        }
        out.bytes.resize(luma + 2 * chroma);
        std::memcpy(out.bytes.data(), p.bytes.data(), luma);
        const uint8_t* uv = p.bytes.data() + luma;
        for (size_t i = 0; i < chroma; ++i) {
            out.bytes[out.uAt + i] = uv[2 * i];
            out.bytes[out.vAt + i] = uv[2 * i + 1];
        }
        return true;
    }

    std::vector<uint8_t> rgba = pictureRgba(p);
    if (rgba.empty()) return false;
    if (pictureHasAlpha(p.format)) {
        for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
            const int a = rgba[i + 3];
            if (a == 255) continue;
            for (int c = 0; c < 3; ++c) rgba[i + c] = static_cast<uint8_t>((rgba[i + c] * a + 127) / 255);
            rgba[i + 3] = 255;
        }
    }
    if (!sameSize) rgba = resized(rgba, p.width, p.height, width, height);
    const int ew = width + (width & 1), eh = height + (height & 1);
    if (ew != width || eh != height) rgba = evened(rgba, width, height, ew, eh);

    const size_t luma = static_cast<size_t>(ew) * eh, chroma = luma / 4;
    out.strideY = ew;
    out.strideC = ew / 2;
    out.uAt = luma;
    out.vAt = luma + chroma;
    out.bytes.resize(luma + 2 * chroma);
    rgbaToI420(rgba.data(), ew * 4, ew, eh, out.bytes.data(), ew, out.bytes.data() + out.uAt, ew / 2,
               out.bytes.data() + out.vAt, ew / 2);
    return true;
}

} // namespace bro::video
