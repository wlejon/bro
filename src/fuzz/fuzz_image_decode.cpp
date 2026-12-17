// Fuzz harness for broimage untrusted image decoders (PNG, JPEG, GIF, BMP,
// ICO, TIFF, HEIF/AVIF container, KTX2) under bounded memory limits.

#include "fuzz_driver.h"

#include <broimage/decode.h>
#include <broimage/heif.h>
#include <broimage/ktx2.h>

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
}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> seeds = {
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
    return bro::fuzz::runStandalone("bro_fuzz_image_decode", argc, argv, seeds, 5000, 16384);
}
#endif
