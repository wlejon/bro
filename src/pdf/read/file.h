#pragma once

// The bytes of a file on disk. A large one is not read but mapped into memory,
// so that only the parts that are looked at are fetched.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>

namespace bro::pdf::read {

struct FileBytes {
    std::shared_ptr<const void> keep;   // holds them
    std::span<const uint8_t> bytes;
};

/// False with `why`.
bool openFile(const std::filesystem::path& path, uintmax_t largest, FileBytes& out, std::string& why);

/// Puts the file `made` in the place of `path`, which may be one that is mapped:
/// where the system will not replace such a file, it is moved aside, and
/// deleted once nothing maps it any longer. False when neither can be done;
/// `path` is then as it was, and `made` is gone.
bool replaceFile(const std::filesystem::path& made, const std::filesystem::path& path);

} // namespace bro::pdf::read
