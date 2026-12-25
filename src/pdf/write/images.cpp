#include "pdf/write/images.h"

#include "gfx/gpu.h"

#include <broimage/encode.h>

#include <algorithm>
#include <string_view>
#include <vector>

namespace bro::pdf::write {

namespace {

struct Jpeg {
    int width = 0, height = 0, channels = 0;
    int orientation = 1;
};

// What a baseline or progressive JPEG's markers say of it.
bool readJpeg(const std::string& b, Jpeg& out) {
    const auto u8 = [&](size_t k) { return k < b.size() ? int(static_cast<unsigned char>(b[k])) : 0; };
    const auto u16 = [&](size_t k) { return u8(k) << 8 | u8(k + 1); };
    if (u8(0) != 0xFF || u8(1) != 0xD8) return false;
    for (size_t i = 2; i + 4 <= b.size();) {
        if (u8(i) != 0xFF) return false;
        const int marker = u8(i + 1);
        if (marker == 0xFF) {
            ++i;
            continue;
        }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
            i += 2;
            continue;
        }
        const size_t length = size_t(u16(i + 2)), body = i + 4;
        if (length < 2 || i + 2 + length > b.size()) return false;
        if (marker == 0xE1 && length > 16 && b.compare(body, 6, std::string("Exif\0\0", 6)) == 0) {
            const size_t tiff = body + 6, end = i + 2 + length;
            const bool little = u8(tiff) == 'I';
            const auto t16 = [&](size_t k) { return little ? u8(k) | u8(k + 1) << 8 : u16(k); };
            const auto t32 = [&](size_t k) {
                return little ? size_t(t16(k)) | size_t(t16(k + 2)) << 16 : size_t(t16(k)) << 16 | size_t(t16(k + 2));
            };
            const size_t ifd = tiff + t32(tiff + 4);
            if (ifd + 2 <= end) {
                const int entries = t16(ifd);
                for (int k = 0; k < entries && ifd + 2 + size_t(k) * 12 + 12 <= end; ++k) {
                    const size_t e = ifd + 2 + size_t(k) * 12;
                    if (t16(e) == 0x0112) {
                        const int o = t16(e + 8);
                        if (o >= 1 && o <= 8) out.orientation = o;
                    }
                }
            }
        }
        if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
            // Readers know the baseline, extended and progressive kinds.
            if (marker > 0xC2 || u8(body) != 8) return false;
            out.height = u16(body + 1);
            out.width = u16(body + 3);
            out.channels = u8(body + 5);
            return out.width > 0 && out.height > 0 && (out.channels == 1 || out.channels == 3);
        }
        if (marker == 0xDA) return false;
        i += 2 + length;
    }
    return false;
}

// Where a point of the stored picture's unit square (y down) is once turned
// as the EXIF orientation says.
gfx::Matrix turned(int orientation) {
    switch (orientation) {
    case 2: return {-1, 0, 0, 1, 1, 0};
    case 3: return {-1, 0, 0, -1, 1, 1};
    case 4: return {1, 0, 0, -1, 0, 1};
    case 5: return {0, 1, 1, 0, 0, 0};
    case 6: return {0, 1, -1, 0, 1, 0};
    case 7: return {0, -1, -1, 0, 1, 1};
    case 8: return {0, -1, 1, 0, 0, 1};
    default: return {};
    }
}

// A PNG's compressed rows, which are what FlateDecode takes with its predictor.
std::string rowsOfPng(const std::vector<uint8_t>& png) {
    std::string out;
    const auto u32 = [&](size_t k) {
        return size_t(png[k]) << 24 | size_t(png[k + 1]) << 16 | size_t(png[k + 2]) << 8 | size_t(png[k + 3]);
    };
    for (size_t i = 8; i + 12 <= png.size();) {
        const size_t length = u32(i);
        if (i + 12 + length > png.size()) break;
        if (png[i + 4] == 'I' && png[i + 5] == 'D' && png[i + 6] == 'A' && png[i + 7] == 'T')
            out.append(reinterpret_cast<const char*>(png.data()) + i + 8, length);
        i += 12 + length;
    }
    return out;
}

int addPlane(Doc& doc, const std::vector<uint8_t>& plane, int width, int height, int channels, const std::string& more) {
    std::string dict = "/Type /XObject /Subtype /Image /Width " + std::to_string(width) + " /Height " +
                       std::to_string(height) + " /ColorSpace " + (channels == 3 ? "/DeviceRGB" : "/DeviceGray") +
                       " /BitsPerComponent 8" + more;
    std::vector<uint8_t> png;
    if (broimage::encode_png_memory(png, plane.data(), width, height, channels)) {
        const std::string rows = rowsOfPng(png);
        if (!rows.empty()) {
            dict += " /Filter /FlateDecode /DecodeParms << /Predictor 15 /Colors " + std::to_string(channels) +
                    " /BitsPerComponent 8 /Columns " + std::to_string(width) + " >>";
            return doc.addStream(dict, rows, false);
        }
    }
    return doc.addStream(dict, {reinterpret_cast<const char*>(plane.data()), plane.size()});
}

} // namespace

int Images::pixels(const uint8_t* rgba, int width, int height, size_t stride, bool premultiplied, bool smooth) {
    if (!rgba || width <= 0 || height <= 0) return 0;
    const size_t count = size_t(width) * size_t(height);
    std::vector<uint8_t> straight(count * 4);
    for (int y = 0; y < height; ++y) {
        const uint8_t* from = rgba + size_t(y) * stride;
        uint8_t* to = straight.data() + size_t(y) * size_t(width) * 4;
        if (premultiplied) gfx::unpremultiply(from, to, size_t(width));
        else std::copy(from, from + size_t(width) * 4, to);
    }
    bool opaque = true, clear = true, grey = true;
    for (size_t k = 0; k < count; ++k) {
        const uint8_t* p = &straight[k * 4];
        opaque = opaque && p[3] == 255;
        clear = clear && p[3] == 0;
        grey = grey && (p[3] == 0 || (p[0] == p[1] && p[1] == p[2]));
    }
    if (clear) return 0;

    const std::string_view all(reinterpret_cast<const char*>(straight.data()), straight.size());
    const uint64_t shape = (uint64_t(width) << 32 | uint64_t(uint32_t(height))) * 2 + (smooth ? 1 : 0);
    const auto [known, fresh] = same_.try_emplace(std::pair<uint64_t, uint64_t>(hash64(all, shape), hash64(all, ~shape)), 0);
    if (!fresh) return known->second;

    std::string more = smooth ? mix_ : "";
    if (!opaque) {
        std::vector<uint8_t> alpha(count);
        for (size_t k = 0; k < count; ++k) alpha[k] = straight[k * 4 + 3];
        more += " /SMask " + Doc::ref(addPlane(doc_, alpha, width, height, 1, smooth ? mix_ : ""));
    }
    const size_t channels = grey ? 1 : 3;
    std::vector<uint8_t> colour(count * channels);
    for (size_t k = 0; k < count; ++k)
        for (size_t c = 0; c < channels; ++c) colour[k * channels + c] = straight[k * 4 + c];
    return known->second = addPlane(doc_, colour, width, height, int(channels), more);
}

int Images::jpeg(const std::string& bytes, const PictureFile& file, const gfx::Image& image, gfx::Matrix& picture) {
    Jpeg j;
    if (!readJpeg(bytes, j)) return 0;
    const int turn = file.upright ? j.orientation : 1;
    const bool sideways = turn >= 5;
    if ((sideways ? j.height : j.width) != image.width() || (sideways ? j.width : j.height) != image.height()) return 0;
    picture = turned(turn);
    return doc_.addStream("/Type /XObject /Subtype /Image /Width " + std::to_string(j.width) + " /Height " +
                              std::to_string(j.height) + " /ColorSpace " +
                              (j.channels == 3 ? "/DeviceRGB" : "/DeviceGray") +
                              " /BitsPerComponent 8" + mix_ + " /Filter /DCTDecode",
                          bytes, false);
}

Images::Placed Images::of(const gfx::ImageRef& image, bool smooth) {
    if (!image) return {};
    const auto [it, fresh] = placed_.try_emplace(image->id() * 2 + (smooth ? 1 : 0));
    if (!fresh) return it->second;
    Placed out;
    if (files_ && smooth) {
        const PictureFile file = files_(image->id());
        if (!file.bytes.empty()) out.object = jpeg(file.bytes, file, *image, out.picture);
    }
    if (out.object == 0) {
        out.picture = {};
        if (const gfx::ImageRef r = readable(image))
            out.object = pixels(r->pixels(), r->width(), r->height(), size_t(r->width()) * 4, r->premultiplied(), smooth);
    }
    return it->second = out;
}

gfx::ImageRef Images::readable(const gfx::ImageRef& image) {
    if (!image || image->pixels()) return image;
    if (!image->texture() || !gpu_) return nullptr;
    const auto [it, fresh] = read_.try_emplace(image->id());
    if (!fresh) return it->second;
    const int w = image->width(), h = image->height();
    std::vector<uint8_t> rgba(size_t(w) * size_t(h) * 4);
    if (gpu_->read(*image->texture(), {0, 0, w, h}, rgba.data(), size_t(w) * 4))
        it->second = gfx::Image::copy(rgba.data(), w, h, size_t(w) * 4, true);
    return it->second;
}

} // namespace bro::pdf::write
