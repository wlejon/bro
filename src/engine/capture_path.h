#pragma once

// Shared by the headless capture APIs (screenshot, screenshotCanvas): make the
// destination writable before handing the path to the PNG encoder.
//
// These APIs exist to dump artifacts from automated runs, and a test that writes
// its frames to `tests/out/` should not fail because nothing has created
// `tests/out/` yet — the encoder just gets a fopen failure and the binding
// reports a bare "screenshot failed", which says nothing about the cause and
// costs a debugging session to work out. Creating the parent directory is what
// every screenshot tool does; the app should not have to.

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include <broimage/encode.h>

namespace bro {

/// Create `path`'s parent directory if it is missing. Returns false only when
/// the directory does not exist and cannot be created — a caller that gets
/// false should report the path, since that is the part the user can fix.
/// A path with no parent component (a bare filename) is trivially fine.
inline bool ensureParentDir(const std::string& path) {
    std::error_code ec;
    std::filesystem::path parent = std::filesystem::path(path).parent_path();
    if (parent.empty()) return true;
    if (std::filesystem::exists(parent, ec)) return true;
    std::filesystem::create_directories(parent, ec);
    return !ec;
}

/// Write a capture as a PNG at `path`, its directory made as needed. Under
/// BRO_CAPTURES (a directory: engine/build_compare.h runs a script so) a copy
/// goes there too, numbered in the order the captures were taken.
inline bool writeCapture(const std::string& path, const uint8_t* pixels, int width, int height) {
    if (!ensureParentDir(path) || !broimage::encode_png_file(path, pixels, width, height, 4)) return false;
    if (const char* dir = std::getenv("BRO_CAPTURES"); dir && *dir) {
        static std::atomic<int> taken{0};
        char number[16];
        std::snprintf(number, sizeof number, "%03d-", ++taken);
        const auto u8 = [](const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); };
        std::filesystem::path to = u8(dir) / (std::string(number) + u8(path).stem().string() + ".png");
        std::error_code ec;
        std::filesystem::copy_file(u8(path), to, std::filesystem::copy_options::overwrite_existing, ec);
    }
    return true;
}

}  // namespace bro
