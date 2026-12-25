// Fuzz harness for broimage untrusted image decoders (PNG, JPEG, GIF, BMP,
// ICO, TIFF, HEIF/AVIF container, JPEG XL, OpenEXR, PSD, PNM, QOI, DDS, KTX2)
// under bounded memory limits.

#include "fuzz_driver.h"

#include <broimage/decode.h>
#include <broimage/exr.h>
#include <broimage/formats.h>
#include <broimage/heif.h>
#include <broimage/ktx2.h>
#include <broimage/psd.h>

#include <algorithm>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size == 0) return 0;
    const size_t clamped = std::min<size_t>(size, 65536);

    int w = 0, h = 0, ch = 0;
    (void)broimage::probe_dimensions_memory(data, clamped, &w, &h, &ch);
    (void)broimage::gif_frame_count(data, clamped);
    (void)broimage::is_heif(data, clamped);

    broimage::DecodeLimits limits;
    limits.max_width = 512;
    limits.max_height = 512;
    limits.max_bytes = 4u * 1024u * 1024u;

    broimage::Animation anim;
    std::string err;
    (void)broimage::decode_memory_bounded(data, clamped, limits, anim, &err);

    // The readers of files of several pictures, and the deeper decodes, of what is small.
    if (w > 0 && h > 0 && w <= 512 && h <= 512) {
        std::vector<broimage::ExrPart> parts;
        (void)broimage::decode_exr(data, clamped, parts, &err);
        broimage::PsdDocument document;
        (void)broimage::decode_psd(data, clamped, document, true, &err);
        broimage::ImageU16 deep;
        (void)broimage::decode_memory_u16(data, clamped, deep, &err);
        broimage::ImageF32 real;
        (void)broimage::decode_memory_f32(data, clamped, real, &err);
    }

    // Also exercise KTX2 transcoder when the buffer starts with KTX2 magic or on 1/8th of inputs.
    if (clamped >= 12 && (data[0] == 0xAB || (data[0] & 7u) == 0)) {
        (void)broimage::transcode_ktx2(data, clamped, broimage::Ktx2Format::RGBA8);
    }
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
namespace {
template <size_t N>
std::string lit(const char (&s)[N]) {
    return std::string(s, N - 1);
}

// A file of each format broimage writes.
void addWritten(std::vector<std::string>& seeds) {
    constexpr int kW = 9, kH = 7;
    std::vector<uint8_t> px(kW * kH * 4), file;
    std::vector<uint16_t> deep(px.size());
    std::vector<float> light(px.size());
    for (size_t i = 0; i < px.size(); ++i) {
        px[i] = static_cast<uint8_t>(i * 37 % 251);
        deep[i] = static_cast<uint16_t>(i * 4099);
        light[i] = static_cast<float>(i % 17) / 8;
    }
    const auto keep = [&](bool made) { if (made) seeds.emplace_back(file.begin(), file.end()); };
    keep(broimage::encode_jxl_memory(file, px.data(), kW, kH, 4));
    keep(broimage::encode_jxl_memory(file, deep.data(), kW, kH, 1));
    keep(broimage::encode_tiff_memory(file, deep.data(), kW, kH, 3));
    keep(broimage::encode_tiff_memory(file, light.data(), kW, kH, 4));
    keep(broimage::encode_hdr_memory(file, light.data(), kW, kH, 3));
    keep(broimage::encode_pfm_memory(file, light.data(), kW, kH, 3));
    keep(broimage::encode_qoi_memory(file, px.data(), kW, kH, 4));
    keep(broimage::encode_bmp_memory(file, px.data(), kW, kH, 4));
    keep(broimage::encode_tga_memory(file, px.data(), kW, kH, 4));
    keep(broimage::encode_pnm_memory(file, px.data(), kW, kH, 4));
    for (const auto how : {broimage::ExrCompression::None, broimage::ExrCompression::Rle, broimage::ExrCompression::Zip})
        keep(broimage::encode_exr_memory(file, light.data(), kW, kH, 4, broimage::ExrType::Half, how));

    broimage::PsdDocument document;
    document.width = kW;
    document.height = kH;
    broimage::PsdLayer layer;
    layer.name = "layer";
    layer.pixels.width = kW;
    layer.pixels.height = kH;
    layer.pixels.u8 = px;
    layer.mask.pixels.width = 3;
    layer.mask.pixels.height = 2;
    layer.mask.pixels.u8.assign(6, 90);
    document.layers.push_back(layer);
    keep(broimage::encode_psd(file, document));

    // A DDS of one BC7 block, its other bytes the header's zeros.
    std::string dds(148 + 16, '\0');
    dds.replace(0, 5, "DDS \x7c");
    dds[12] = dds[16] = 4;
    dds[80] = 4;
    dds.replace(84, 4, "DX10");
    dds[128] = 98;
    dds[148] = 0x40;
    seeds.push_back(dds);
}
}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> seeds = {
        // Minimal 1x1 PNG
        lit("\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR\x00\x00\x00\x01\x00\x00\x00\x01"
            "\x08\x06\x00\x00\x00\x1f\x15\xc4\x89\x00\x00\x00\nIDATx\x9c" "c\x00\x01"
            "\x00\x00\x05\x00\x01\r\n-\xb4\x00\x00\x00\x00IEND\xae" "B`\x82"),
        // Minimal GIF89a 1x1
        lit("GIF89a\x01\x00\x01\x00\x80\x00\x00\xff\x00\x00\x00\x00\x00,\x00\x00\x00\x00"
            "\x01\x00\x01\x00\x00\x02\x02" "D\x01\x00;"),
        // Minimal JPEG header
        lit("\xff\xd8\xff\xe0\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00"
            "\xff\xc0\x00\x0b\x08\x00\x01\x00\x01\x01\x01\x11\x00\xff\xd9"),
        // Minimal little-endian TIFF header + IFD
        lit("II*\x00\x08\x00\x00\x00\x04\x00"
            "\x00\x01\x04\x00\x01\x00\x00\x00\x01\x00\x00\x00"
            "\x01\x01\x04\x00\x01\x00\x00\x00\x01\x00\x00\x00"
            "\x02\x01\x03\x00\x01\x00\x00\x00\x08\x00\x00\x00"
            "\x11\x01\x04\x00\x01\x00\x00\x00\x40\x00\x00\x00"
            "\x00\x00\x00\x00\xff\x00\x00\xff"),
        // Minimal ICO header + 1x1 DIB
        lit("\x00\x00\x01\x00\x01\x00\x01\x01\x00\x00\x01\x00\x20\x00\x30\x00\x00\x00\x16\x00\x00\x00"
            "\x28\x00\x00\x00\x01\x00\x00\x00\x02\x00\x00\x00\x01\x00\x20\x00\x00\x00\x00\x00"
            "\x04\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
            "\xff\x00\x00\xff\x00\x00\x00\x00"),
        // Minimal HEIF ftyp + meta box
        lit("\x00\x00\x00\x18" "ftypavif\x00\x00\x00\x00mif1avif"
            "\x00\x00\x00\x14meta\x00\x00\x00\x00\x00\x00\x00\x08pitm"),
        // Minimal KTX2 identifier
        lit("\xabKTX 20\xbb\r\n\x1a\n\x00\x00\x00\x00\x01\x00\x00\x00\x04\x00\x00\x00\x04\x00\x00\x00"),
    };
    addWritten(seeds);
    return bro::fuzz::runStandalone("bro_fuzz_image_decode", argc, argv, seeds, 5000, 16384);
}
#endif
