// A `File` for a path on disk — what a drop and an <input type=file> pick
// hand a page. The class is brokit's (`File`, host_brokit.cpp installs it),
// so a dropped file and one built by `new File([...], name)` are the same
// kind of object down to `instanceof`; what this adds is bytes left on the
// disk until read, the MIME type the extension implies, and the non-standard
// `.path`. Not a
// web property, and deliberately kept: a drop or a pick is the one moment a
// page is handed a real filesystem path (docs/paths-api.js, docs/file-api.js).

#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_brokit.h"
#include "api/api.h"  // brokit::api::makeFileOnDisk
#include "api/fs_async.h"  // brokit::api::fileTimeToUnixMs

#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

std::string mimeForName(const std::string& name) {
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos || dot + 1 >= name.size()) return "";
    std::string ext = name.substr(dot + 1);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    static const std::pair<const char*, const char*> kTable[] = {
        {"png", "image/png"},    {"jpg", "image/jpeg"},  {"jpeg", "image/jpeg"},
        {"gif", "image/gif"},    {"webp", "image/webp"}, {"bmp", "image/bmp"},
        {"svg", "image/svg+xml"}, {"tif", "image/tiff"}, {"tiff", "image/tiff"},
        {"apng", "image/apng"},  {"avif", "image/avif"}, {"heic", "image/heic"},
        {"heif", "image/heif"},  {"ico", "image/x-icon"}, {"jxl", "image/jxl"},
        {"exr", "image/x-exr"},  {"hdr", "image/vnd.radiance"},
        {"psd", "image/vnd.adobe.photoshop"}, {"psb", "image/vnd.adobe.photoshop"},
        {"dng", "image/x-adobe-dng"}, {"dds", "image/vnd-ms.dds"},
        {"qoi", "image/qoi"},    {"tga", "image/x-tga"}, {"pfm", "image/x-portable-floatmap"},
        {"pbm", "image/x-portable-bitmap"}, {"pgm", "image/x-portable-graymap"},
        {"ppm", "image/x-portable-pixmap"}, {"pnm", "image/x-portable-anymap"},
        {"pam", "image/x-portable-anymap"},
        {"json", "application/json"}, {"js", "text/javascript"},
        {"mjs", "text/javascript"},   {"css", "text/css"},
        {"html", "text/html"},   {"txt", "text/plain"},  {"md", "text/plain"},
        {"wav", "audio/wav"},    {"mp3", "audio/mpeg"},  {"ogg", "audio/ogg"},
        {"webm", "video/webm"},  {"mp4", "video/mp4"},
        {"glb", "model/gltf-binary"}, {"gltf", "model/gltf+json"},
        {"zip", "application/zip"},   {"wasm", "application/wasm"},
    };
    for (const auto& [k, v] : kTable)
        if (ext == k) return v;
    return "";
}

std::string fileNameOf(const std::filesystem::path& p) {
    const std::u8string u = p.filename().u8string();
    return std::string(u.begin(), u.end());
}

std::filesystem::path u8path(const std::string& s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

}  // namespace

std::string mimeTypeForFileName(const std::string& name) { return mimeForName(name); }

// **The bytes stay on the disk until the page reads them** (brokit's
// `makeFileOnDisk`). This read the whole file first — a byte at a time through
// `istreambuf_iterator`, then a copy into a typed array sized through a
// `uint32_t` — so a 12 GB video dropped on ffmpeg-bro froze the window for a
// minute and then crashed it, for a page that wanted only `.path`. `size`,
// `name`, `type` and `slice` need no read; `arrayBuffer`, `text`, a FileReader
// and an object URL read it when they are asked.
Value makeFileFromPath(const std::string& path) {
    std::error_code ec;
    const std::filesystem::path fsPath = u8path(path);

    // Unreadable (a directory, a permission error, a path that names nothing)
    // is undefined, as it was: the caller stands a descriptor in for it.
    if (!std::filesystem::is_regular_file(fsPath, ec) || ec) return ev::undefined();
    const uint64_t size = std::filesystem::file_size(fsPath, ec);
    if (ec) return ev::undefined();
    {
        std::ifstream probe(fsPath, std::ios::binary);
        if (!probe) return ev::undefined();
    }

    const std::string name = fileNameOf(fsPath);
    // Best effort, and zero when the clock is unreadable: `lastModified` is
    // metadata a drop handler may print, never something it branches on.
    double lastModified = 0.0;
    const auto mtime = std::filesystem::last_write_time(fsPath, ec);
    if (!ec) lastModified = brokit::api::fileTimeToUnixMs(mtime);

    ev::Persistent file(brokit::api::makeFileOnDisk(path, name, mimeForName(name),
                                                    lastModified, size));
    ev::Persistent pathV(ev::fromUtf8(path));
    file.set(ev::setProperty(file.get(), "path", pathV.get()));
    return file.get();
}

Value makeFileOrDescriptorFromPath(const std::string& path) {
    Value f = makeFileFromPath(path);
    if (!ev::isUndefined(f)) return f;
    // Unreadable (a directory, a permission error, a path that only names a
    // file): a plain {name, path, size: 0} stands in so the list never has a
    // hole in it — it passes the shape checks a page makes and fails every
    // read, which is the honest answer for bytes that are not there.
    ObjectBuilder d;
    d.set("name", ev::fromUtf8(fileNameOf(u8path(path))));
    d.set("path", ev::fromUtf8(path));
    d.set("size", ev::fromDouble(0));
    d.set("type", ev::fromUtf8(mimeForName(path)));
    return d.get();
}

}  // namespace bro::bronze_host
