#include "util/media_file.h"

#include "util/load_timing.h"
#include "util/object_url.h"
#include "util/remote_asset.h"
#include "util/resource_interceptor.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <system_error>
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
    const auto keep = [&file](const char* bytes, size_t size) {
        file->path = freshPath();
        if (file->path.empty()) return;
        file->temporary = true;
        std::ofstream out(pathOf(file->path), std::ios::binary);
        out.write(bytes, static_cast<std::streamsize>(size));
    };
    const bool own = isObjectURL(urlOrPath) || urlOrPath.rfind("data:", 0) == 0;
    std::optional<LoadTimer> timer;
    if (!own) timer.emplace(urlOrPath, ResourceKind::Media);
    if (resourceInterceptorInstalled() && !own) {
        if (const auto answer = interceptResource(urlOrPath, ResourceKind::Media)) {
            if (!answer->failed) {
                keep(answer->bytes.data(), answer->bytes.size());
                timer->loaded(answer->bytes.size());
            }
            return file;
        }
    }
    const auto sized = [&](const std::string& path) {
        std::error_code ec;
        const auto size = std::filesystem::file_size(pathOf(path), ec);
        if (timer && !ec) timer->loaded(static_cast<uint64_t>(size));
    };
    if (isHttpUrl(urlOrPath)) {
        if (!fetchRemoteCached(urlOrPath).empty()) {
            file->path = remoteCachePath(urlOrPath);
            sized(file->path);
        }
        return file;
    }
    if (std::vector<uint8_t> bytes; inlineURLBytes(urlOrPath, bytes)) {
        keep(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return file;
    }
    if (isObjectURL(urlOrPath)) return file;   // one that was revoked
    file->path = urlOrPath;
    sized(file->path);
    return file;
}

} // namespace bro::util
