// Fuzz harness for the AVIF encoder: pictures of all small sizes, flat, noisy
// and in between, at every setting. What is written is read again, and is the
// same picture where it is said to be lossless.

#include "fuzz_driver.h"

#include "render/avif_av1.h"
#include "render/avif_encode.h"

#include <broimage/decode.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size < 6 || size > (1 << 15)) return 0;
    static const bool ready = (bro::render::registerAvifDecoder(), true);
    (void)ready;
    const int w = 1 + data[0] % 200, h = 1 + data[1] % 200;
    bro::render::AvifOptions options;
    options.quality = data[2] % 101;
    options.lossless = (data[3] & 1) != 0;
    options.depth = (data[3] & 2) ? 10 : 8;
    options.fullChroma = (data[3] & 4) != 0;
    const bool opaque = (data[3] & 8) != 0;
    const size_t run = 1 + data[4] % 64;   // how many bytes of the picture each byte makes
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    for (size_t i = 0; i < rgba.size(); ++i) rgba[i] = opaque && i % 4 == 3 ? 255 : data[5 + (i / run) % (size - 5)];

    std::vector<uint8_t> file;
    std::string why;
    const auto wrong = [&](const char* what) {
        std::fprintf(stderr, "%dx%d quality %d lossless %d depth %d 4:4:4 %d: %s %s\n", w, h, options.quality, options.lossless,
                     options.depth, options.fullChroma, what, why.c_str());
        std::abort();
    };
    if (!bro::render::encodeAvif(rgba.data(), w, h, w * 4, options, file, &why)) wrong("not written:");
    broimage::Image back;
    if (!broimage::decode_memory(file.data(), file.size(), back, &why)) wrong("not read:");
    if (back.width != w || back.height != h) wrong("another size");
    if (options.lossless && back.pixels != rgba) wrong("not the same picture");
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    using bro::fuzz::lit;
    const std::vector<std::string> seeds = {
        lit("\x07\x07\x32\x09\x00\x10\x80\xff\x20"),
        lit("\x3f\x21\x64\x04\x03\x10\x80\xff\x20\x55\x99\x00\x42"),
        lit("\xc7\x40\x05\x0a\x3f\x10\x80\xff\x20\x55\x99\x00\x42"),
    };
    return bro::fuzz::runStandalone("bro_fuzz_avif_encode", argc, argv, seeds, 1500, 1024);
}
#endif
