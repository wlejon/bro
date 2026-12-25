// Fuzz harness for bro.ocr: a small page made of runs of ink, as bytes say, read.

#include "fuzz_driver.h"

#include "ocr/read.h"

#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size < 4 || size > (1 << 15)) return 0;
    const int w = 1 + (data[0] | (data[1] & 1) << 8), h = 1 + data[2];
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 255);
    const size_t pixels = rgba.size() / 4;
    // Each byte: how many pixels go on (the low bits), and of what grey.
    for (size_t at = 0, i = 3; i < size && at < pixels; ++i) {
        const uint8_t grey = static_cast<uint8_t>((data[i] >> 5) * 36);
        for (int n = 1 + (data[i] & 31); n > 0 && at < pixels; --n, ++at)
            for (int c = 0; c < 3; ++c) rgba[at * 4 + static_cast<size_t>(c)] = grey;
    }
    bro::ocr::Options options;
    options.seconds = 2;
    (void)bro::ocr::read(rgba.data(), w, h, options);
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    using bro::fuzz::lit;
    std::string bars = lit("\x7f\x00\x3f");
    for (int i = 0; i < 1200; ++i) bars += static_cast<char>(i % 2 ? 0x02 : 0xe6);
    const std::vector<std::string> seeds = {bars, lit("\x20\x00\x20\xff\x05\xff\x05\xff\x05\xff\x05\xff\x05")};
    return bro::fuzz::runStandalone("bro_fuzz_ocr", argc, argv, seeds, 300, 2048);
}
#endif
