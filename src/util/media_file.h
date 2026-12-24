#pragma once

#include <memory>
#include <string>

namespace bro::util {

/// The file that a media element's URL is read from. A path is its own; the
/// bytes a blob: or data: URL stands for are written to a file of their own,
/// which goes with the last holder; an http(s) URL is fetched whole into the
/// document's cache (remote_asset.h), which takes as long as it takes.
struct MediaFile {
    std::string path;       // "" when there are no such bytes
    bool temporary = false;
    MediaFile() = default;
    MediaFile(const MediaFile&) = delete;
    MediaFile& operator=(const MediaFile&) = delete;
    ~MediaFile();
};
std::shared_ptr<MediaFile> mediaFileOf(const std::string& urlOrPath);

} // namespace bro::util
