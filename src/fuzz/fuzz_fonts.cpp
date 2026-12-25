// Fuzz harness for WOFF and WOFF2 files, and for what is unpacked from them
// packed again.

#include "fuzz_driver.h"

#include "gfx/woff.h"

#include <span>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size > (1 << 18)) return 0;
    std::string error;
    const std::span<const uint8_t> file(data, size);
    std::vector<uint8_t> font;
    if (bro::gfx::isWoff(file)) font = bro::gfx::unpackWoff(file, error);
    else font.assign(data, data + size);
    if (!font.empty() && font.size() < (1 << 20)) (void)bro::gfx::packWoff2(font, 1, error);
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    using bro::fuzz::lit;
    const std::vector<std::string> seeds = {
        lit("wOFF\x00\x01\x00\x00\x00\x00\x00\x44\x00\x01\x00\x00\x00\x00\x00\x20\x00\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
            "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
            "cvt \x00\x00\x00\x40\x00\x00\x00\x04\x00\x00\x00\x04\x00\x00\x00\x00" "abcd"),
        lit("wOF2\x00\x01\x00\x00\x00\x00\x00\x40\x00\x01\x00\x00\x00\x00\x00\x20\x00\x00\x00\x08\x00\x01\x00\x00\x00\x00\x00\x00"
            "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x08\x04\x0b\x01\x80" "abcd\x03"),
        lit("\x00\x01\x00\x00\x00\x01\x00\x10\x00\x00\x00\x00" "head\x00\x00\x00\x00\x00\x00\x00\x1c\x00\x00\x00\x36") + std::string(54, '\0'),
    };
    return bro::fuzz::runStandalone("bro_fuzz_fonts", argc, argv, seeds, 3000, 4096);
}
#endif
