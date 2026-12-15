// Fuzz harness for bro's terminal VT/ANSI/OSC/DCS/Kitty/Sixel parser
// (bro::terminal::TermSession + bropty parser thread & frame snapshot).

#include "fuzz_driver.h"

#include "terminal/term_session.h"

#include <algorithm>
#include <string_view>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size == 0) return 0;
    const size_t clamped = std::min<size_t>(size, 8192);

    // Derive bounded grid dimensions from the first two bytes (1..120 x 1..40).
    const int cols = 1 + static_cast<int>(data[0] % 120u);
    const int rows = 1 + static_cast<int>((clamped > 1 ? data[1] : 24u) % 40u);

    bro::terminal::TermSession session(cols, rows);
    const std::string_view payload(reinterpret_cast<const char*>(data), clamped);

    // Split into two chunks to exercise state transitions across feed() calls.
    const size_t mid = clamped / 2;
    session.feed(payload.substr(0, mid));
    if ((data[0] & 3u) == 1) {
        session.resize(1 + static_cast<int>((cols + 7) % 120), 1 + static_cast<int>((rows + 3) % 40), 8, 16);
    }
    session.feed(payload.substr(mid));
    (void)session.screenText();
    (void)session.cursor();
    (void)session.acquireFrame();
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    const std::vector<std::string> seeds = {
        "\x1b[38;2;255;128;0mHello \x1b[1;4:3mworld\x1b[0m\r\n",
        "\x1b]7;file://host/tmp/dir%20with%20spaces\x07\x1b]0;title\x1b\\",
        "\x1b_Ga=T,f=32,s=2,v=2;AAAAAAAAAAAAAAAAAAAAAA==\x1b\\",
        "\x1bPq#0;2;0;0;0#1;2;100;0;0#1!10~-#0!10~\x1b\\",
        "\x1b[?2026h\x1b[2J\x1b[H\x1b[9999;9999H\x1b[9999L\x1b[9999M\x1b[?2026l",
        "\xF0\x9F\x98\x80\xCC\x81\xE2\x80\x8D\xF0\x9F\x94\xA5\x1b[10@wide\x1b[3P",
    };
    return bro::fuzz::runStandalone("bro_fuzz_terminal_vt", argc, argv, seeds, 1500, 4096);
}
#endif
