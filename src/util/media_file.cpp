#include "util/media_file.h"

#include "util/object_url.h"
#include "util/remote_asset.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

namespace bro::util {

namespace {

std::filesystem::path pathOf(const std::string& utf8) {
    return std::filesystem::path(reinterpret_cast<const char8_t*>(utf8.c_str()));
}

std::string freshPath() {
    static std::atomic<uint64_t> next{0};
    static const auto run = std::chrono::steady_clock::now().time_since_epoch().count();
    std::error_code ec;
    const auto name = "bro-media-" + std::to_string(run) + "-" + std::to_string(next++);
    const auto path = (std::filesystem::temp_directory_path(ec) / name).u8string();
    return ec ? std::string() : std::string(path.begin(), path.end());
}

} // namespace

MediaFile::~MediaFile() {
    std::error_code ec;
    if (temporary) std::filesystem::remove(pathOf(path), ec);
}

std::shared_ptr<MediaFile> mediaFileOf(const std::string& urlOrPath) {
    auto file = std::make_shared<MediaFile>();
    if (isHttpUrl(urlOrPath)) {
        if (!fetchRemoteCached(urlOrPath).empty()) file->path = remoteCachePath(urlOrPath);
        return file;
    }
    if (std::vector<uint8_t> bytes; inlineURLBytes(urlOrPath, bytes)) {
        file->path = freshPath();
        if (file->path.empty()) return file;
        file->temporary = true;
        std::ofstream out(pathOf(file->path), std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return file;
    }
    if (isObjectURL(urlOrPath)) return file;   // one that was revoked
    file->path = urlOrPath;
    return file;
}

} // namespace bro::util
