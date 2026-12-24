#include "render/system_fonts.h"

#include "gfx/font.h"
#include "util/log.h"

#include <chrono>
#include <mutex>
#include <thread>

namespace bro::render {

namespace {

using Clock = std::chrono::steady_clock;

double msSince(Clock::time_point t) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

struct Warming {
    std::mutex mu;
    bool started = false;
    std::thread worker;

    ~Warming() {
        if (worker.joinable()) worker.join();
    }
};

Warming& warming() {
    static Warming w;
    return w;
}

// Everything the first layout would otherwise do cold: the collection, the
// default face by name, one fallback, and a face's measures.
void warm() {
    const auto t0 = Clock::now();
    gfx::FaceRef face = gfx::matchDefault({});
#ifdef _WIN32
    if (auto named = gfx::matchFamily("Segoe UI", {})) face = named;
    gfx::matchFamily("Arial", {});
#endif
    const double matched = msSince(t0);

    auto t = Clock::now();
    gfx::matchCharacter({}, {}, 0x2022);
    const double fallback = msSince(t);

    t = Clock::now();
    if (face) {
        const gfx::Font font{face, 16.0f};
        font.metrics();
        for (char c : {'W', 'g', '0', ' ', '.', ',', ':', 'A'}) font.advance(font.glyph(static_cast<char32_t>(c)));
    }
    LOG_INFO("System fonts ready in %.1f ms (match %.1f, fallback %.1f, glyphs %.1f)", msSince(t0), matched, fallback,
             msSince(t));
}

} // namespace

void noteFontLookup(const char* what, const char* name, int32_t codepoint, double ms) {
    if (ms < 20.0) return;
    if (codepoint >= 0) {
        LOG_WARN("Slow font lookup: %s('%s', U+%04X) took %.1f ms", what, name ? name : "", codepoint, ms);
    } else {
        LOG_WARN("Slow font lookup: %s('%s') took %.1f ms", what, name ? name : "", ms);
    }
}

void prewarmSystemFonts() {
    Warming& w = warming();
    std::lock_guard lock(w.mu);
    if (w.started) return;
    w.started = true;
    w.worker = std::thread(warm);
}

void waitForSystemFonts() {
    std::thread worker;
    {
        Warming& w = warming();
        std::lock_guard lock(w.mu);
        worker = std::move(w.worker);
    }
    if (worker.joinable()) worker.join();
}

} // namespace bro::render
