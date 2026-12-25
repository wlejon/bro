// What zip and tar share: bytes in and out, gzip, names, extraction.

#include "office/archive.h"

#include "miniz.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace bro::office {

namespace fs = std::filesystem;

namespace {

constexpr size_t kChunk = 64 * 1024;

fs::path toPath(std::string_view utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }

std::string fromPath(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

class MemorySource final : public ByteSource {
public:
    explicit MemorySource(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
    uint64_t size() const override { return bytes_.size(); }
    bool read(uint64_t offset, uint8_t* dst, size_t n) override {
        if (offset > bytes_.size() || n > bytes_.size() - offset) return false;
        if (n) std::memcpy(dst, bytes_.data() + offset, n);
        return true;
    }

private:
    std::vector<uint8_t> bytes_;
};

class FileSource final : public ByteSource {
public:
    explicit FileSource(const fs::path& path) : in_(path, std::ios::binary) {
        if (!in_) return;
        in_.seekg(0, std::ios::end);
        const auto end = in_.tellg();
        size_ = end < 0 ? 0 : static_cast<uint64_t>(end);
    }
    bool ok() const { return static_cast<bool>(in_); }
    uint64_t size() const override { return size_; }
    bool read(uint64_t offset, uint8_t* dst, size_t n) override {
        if (offset > size_ || n > size_ - offset) return false;
        if (n == 0) return true;
        in_.clear();
        in_.seekg(static_cast<std::streamoff>(offset));
        in_.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(n));
        return in_.gcount() == static_cast<std::streamsize>(n);
    }

private:
    std::ifstream in_;
    uint64_t size_ = 0;
};

class MemorySink final : public ByteSink {
public:
    bool write(const uint8_t* data, size_t n) override {
        buf_.insert(buf_.end(), data, data + n);
        at_ += n;
        return true;
    }
    bool patch(uint64_t offset, const uint8_t* data, size_t n) override {
        if (offset < base_ || offset - base_ + n > buf_.size()) return false;
        std::memcpy(buf_.data() + (offset - base_), data, n);
        return true;
    }
    bool close() override { return true; }
    std::vector<uint8_t> take() override {
        base_ += buf_.size();
        std::vector<uint8_t> out;
        out.swap(buf_);
        return out;
    }

private:
    std::vector<uint8_t> buf_;
    uint64_t base_ = 0;
};

class FileSink final : public ByteSink {
public:
    explicit FileSink(const fs::path& path) : out_(path, std::ios::binary | std::ios::trunc) {}
    bool ok() const { return static_cast<bool>(out_); }
    bool write(const uint8_t* data, size_t n) override {
        out_.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(n));
        at_ += n;
        return static_cast<bool>(out_);
    }
    bool patch(uint64_t offset, const uint8_t* data, size_t n) override {
        out_.seekp(static_cast<std::streamoff>(offset));
        out_.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(n));
        out_.seekp(static_cast<std::streamoff>(at_));
        return static_cast<bool>(out_);
    }
    bool close() override {
        out_.close();
        return !out_.fail();
    }

private:
    std::ofstream out_;
};

#ifdef _WIN32
std::string upperAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
    return out;
}
#endif

// The time a file was last written set to `ms` since 1970. The file clock's
// epoch is the library's own, so the distance from now is what is carried over.
void setFileTime(const fs::path& p, int64_t ms) {
    const auto now = std::chrono::system_clock::now();
    const auto then = std::chrono::system_clock::time_point(
        std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::milliseconds(ms)));
    std::error_code ec;
    fs::last_write_time(p, fs::file_time_type::clock::now() +
                               std::chrono::duration_cast<fs::file_time_type::duration>(then - now), ec);
}

// Whether `p` (which exists) is `root` or below it once links are followed.
bool insideRoot(const fs::path& p, const fs::path& root) {
    std::error_code ec;
    const fs::path real = fs::canonical(p, ec);
    if (ec) return false;
    auto r = root.begin();
    auto q = real.begin();
    for (; r != root.end(); ++r, ++q) {
        if (r->empty()) break;
        if (q == real.end() || *q != *r) return false;
    }
    return true;
}

}  // namespace

std::unique_ptr<ByteSource> memorySource(std::vector<uint8_t> bytes) {
    return std::make_unique<MemorySource>(std::move(bytes));
}

std::unique_ptr<ByteSource> fileSource(const std::string& path, std::string& err) {
    std::error_code ec;
    if (fs::is_directory(toPath(path), ec)) {
        err = "'" + path + "' is a folder";
        return nullptr;
    }
    auto s = std::make_unique<FileSource>(toPath(path));
    if (!s->ok()) {
        err = "cannot open '" + path + "'";
        return nullptr;
    }
    return s;
}

std::unique_ptr<ByteSink> memorySink() { return std::make_unique<MemorySink>(); }

std::unique_ptr<ByteSink> fileSink(const std::string& path, std::string& err) {
    auto s = std::make_unique<FileSink>(toPath(path));
    if (!s->ok()) {
        err = "cannot write '" + path + "'";
        return nullptr;
    }
    return s;
}

// ---- names -------------------------------------------------------------------

bool isUtf8(std::string_view s) {
    for (size_t i = 0; i < s.size();) {
        const uint8_t c = static_cast<uint8_t>(s[i]);
        size_t n = 0;
        uint32_t cp = 0;
        if (c < 0x80) { ++i; continue; }
        if (c >= 0xC2 && c <= 0xDF) { n = 1; cp = c & 0x1Fu; }
        else if (c >= 0xE0 && c <= 0xEF) { n = 2; cp = c & 0x0Fu; }
        else if (c >= 0xF0 && c <= 0xF4) { n = 3; cp = c & 0x07u; }
        else return false;
        if (i + n >= s.size()) return false;
        for (size_t k = 1; k <= n; ++k) {
            const uint8_t d = static_cast<uint8_t>(s[i + k]);
            if ((d & 0xC0u) != 0x80u) return false;
            cp = (cp << 6) | (d & 0x3Fu);
        }
        if ((n == 2 && cp < 0x800) || (n == 3 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp <= 0xDFFF))
            return false;
        i += n + 1;
    }
    return true;
}

std::string cp437ToUtf8(std::string_view s) {
    static constexpr char16_t kHigh[] =
        u"\u00C7\u00FC\u00E9\u00E2\u00E4\u00E0\u00E5\u00E7\u00EA\u00EB\u00E8\u00EF\u00EE\u00EC\u00C4\u00C5"
        u"\u00C9\u00E6\u00C6\u00F4\u00F6\u00F2\u00FB\u00F9\u00FF\u00D6\u00DC\u00A2\u00A3\u00A5\u20A7\u0192"
        u"\u00E1\u00ED\u00F3\u00FA\u00F1\u00D1\u00AA\u00BA\u00BF\u2310\u00AC\u00BD\u00BC\u00A1\u00AB\u00BB"
        u"\u2591\u2592\u2593\u2502\u2524\u2561\u2562\u2556\u2555\u2563\u2551\u2557\u255D\u255C\u255B\u2510"
        u"\u2514\u2534\u252C\u251C\u2500\u253C\u255E\u255F\u255A\u2554\u2569\u2566\u2560\u2550\u256C\u2567"
        u"\u2568\u2564\u2565\u2559\u2558\u2552\u2553\u256B\u256A\u2518\u250C\u2588\u2584\u258C\u2590\u2580"
        u"\u03B1\u00DF\u0393\u03C0\u03A3\u03C3\u00B5\u03C4\u03A6\u0398\u03A9\u03B4\u221E\u03C6\u03B5\u2229"
        u"\u2261\u00B1\u2265\u2264\u2320\u2321\u00F7\u2248\u00B0\u2219\u00B7\u221A\u207F\u00B2\u25A0\u00A0";
    std::string out;
    for (const char ch : s) {
        const uint8_t c = static_cast<uint8_t>(ch);
        const uint32_t cp = c < 0x80 ? c : kHigh[c - 0x80];
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0u | (cp >> 6));
            out += static_cast<char>(0x80u | (cp & 0x3Fu));
        } else {
            out += static_cast<char>(0xE0u | (cp >> 12));
            out += static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
            out += static_cast<char>(0x80u | (cp & 0x3Fu));
        }
    }
    return out;
}

std::string unsafeEntryName(std::string_view name) {
    if (name.empty()) return "it is empty";
    if (name.find('\0') != std::string_view::npos) return "it holds a NUL";
    if (name.front() == '/' || name.front() == '\\') return "it is absolute";
    if (name.size() >= 2 && name[1] == ':') return "it names a drive";
    size_t at = 0;
    while (at <= name.size()) {
        size_t end = name.find_first_of("/\\", at);
        if (end == std::string_view::npos) end = name.size();
        const std::string_view part = name.substr(at, end - at);
        if (part == "..") return "it leaves the folder ('..')";
#ifdef _WIN32
        if (part.find_first_of(":*?\"<>|") != std::string_view::npos) return "Windows does not allow it";
        for (const char c : part)
            if (static_cast<uint8_t>(c) < 0x20) return "it holds a control character";
        if (!part.empty() && part != "." && (part.back() == '.' || part.back() == ' '))
            return "it ends in a dot or a space";
        const std::string stem = upperAscii(part.substr(0, part.find('.')));
        static constexpr std::string_view kDevices[] = {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"};
        for (const std::string_view d : kDevices)
            if (stem == d) return "it names a device";
        if (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '0' && stem[3] <= '9')
            return "it names a device";
#endif
        at = end + 1;
    }
    return {};
}

// ---- Archive -----------------------------------------------------------------

int64_t Archive::find(const std::string& name) const {
    const auto it = byName_.find(name);
    return it == byName_.end() ? -1 : static_cast<int64_t>(it->second);
}

void Archive::indexNames() {
    byName_.reserve(entries_.size());
    for (size_t i = 0; i < entries_.size(); ++i) byName_[entries_[i].name] = i;
}

std::string Archive::refuseSize(const ArchiveEntry& e) const {
    if (e.size > limits_.maxEntryBytes)
        return "'" + e.name + "' is " + std::to_string(e.size) + " bytes, over maxEntryBytes (" +
               std::to_string(limits_.maxEntryBytes) + ")";
    if (e.size > (uint64_t{64} << 20) &&
        static_cast<double>(e.size) > limits_.maxRatio * static_cast<double>(std::max<uint64_t>(e.compressedSize, 1)))
        return "'" + e.name + "' expands more than maxRatio (" + std::to_string(static_cast<int64_t>(limits_.maxRatio)) +
               ") times: it looks like a zip bomb";
    return {};
}

bool Archive::readAll(size_t index, std::vector<uint8_t>& out, std::string& err) {
    auto stream = open(index, err);
    if (!stream) return false;
    out.clear();
    out.reserve(static_cast<size_t>(std::min<uint64_t>(entries_[index].size, uint64_t{64} << 20)));
    for (;;) {
        const size_t before = out.size();
        if (!stream->read(out, 1 << 20, err)) return false;
        if (out.size() == before) return true;
    }
}

std::unique_ptr<Archive> openArchive(std::unique_ptr<ByteSource> source, const ArchiveLimits& limits,
                                     std::string& err) {
    uint8_t head[4] = {};
    if (!source->read(0, head, static_cast<size_t>(std::min<uint64_t>(source->size(), 4)))) {
        err = "cannot read the archive";
        return nullptr;
    }
    if (head[0] == 0x1F && head[1] == 0x8B) {
        std::vector<uint8_t> packed(static_cast<size_t>(source->size()));
        if (!source->read(0, packed.data(), packed.size())) {
            err = "cannot read the archive";
            return nullptr;
        }
        std::vector<uint8_t> plain;
        if (!gunzipBytes(packed.data(), packed.size(), limits.maxTotalBytes, plain, err)) return nullptr;
        return openTar(memorySource(std::move(plain)), limits, err);
    }
    uint8_t magic[5] = {};
    if (source->size() >= 512 && source->read(257, magic, 5) && std::memcmp(magic, "ustar", 5) == 0)
        return openTar(std::move(source), limits, err);
    return openZip(std::move(source), limits, err);
}

// ---- extraction --------------------------------------------------------------

bool extractArchive(Archive& archive, const std::string& dir, const ExtractOptions& options, ExtractResult& result,
                    std::string& err) {
    std::vector<size_t> chosen = options.only;
    if (options.all) {
        chosen.resize(archive.entries().size());
        for (size_t i = 0; i < chosen.size(); ++i) chosen[i] = i;
    }
    uint64_t total = 0;
    for (const size_t i : chosen) {
        const ArchiveEntry& e = archive.entries()[i];
        if (const std::string why = unsafeEntryName(e.name); !why.empty()) {
            err = "entry '" + e.name + "' is refused: " + why;
            return false;
        }
        if (e.symlink) {
            err = "entry '" + e.name + "' is refused: it is a link";
            return false;
        }
        if (e.encrypted) {
            err = "entry '" + e.name + "' is encrypted";
            return false;
        }
        total += e.size;
        if (total > archive.limits().maxTotalBytes) {
            err = "the archive expands to more than maxTotalBytes (" + std::to_string(archive.limits().maxTotalBytes) + ")";
            return false;
        }
    }

    std::error_code ec;
    const fs::path base = toPath(dir);
    fs::create_directories(base, ec);
    const fs::path root = fs::canonical(base, ec);
    if (ec) {
        err = "cannot make the folder '" + dir + "'";
        return false;
    }
    // Folders are made one at a time, each checked to be a real one below root.
    std::string checked;
    const auto makeFolders = [&](const fs::path& relative) {
        const std::string key = fromPath(relative);
        if (key.empty() || key == checked) return true;
        fs::path at = root;
        for (const fs::path& part : relative) {
            if (part.empty() || part == ".") continue;
            at /= part;
            std::error_code e2;
            if (fs::create_directory(at, e2)) ++result.directories;
            if (!fs::is_directory(at, e2) || !insideRoot(at, root)) {
                err = "cannot make the folder '" + fromPath(at) + "' (it is a file, or a link out of the target)";
                return false;
            }
        }
        checked = key;
        return true;
    };

    std::vector<uint8_t> buf;
    for (const size_t i : chosen) {
        const ArchiveEntry& e = archive.entries()[i];
        std::string name = e.name;
        std::replace(name.begin(), name.end(), '\\', '/');
        if (e.directory) {
            while (!name.empty() && name.back() == '/') name.pop_back();
            if (!makeFolders(toPath(name))) return false;
            continue;
        }
        const fs::path relative = toPath(name);
        if (!makeFolders(relative.parent_path())) return false;
        const fs::path target = root / relative;
        const fs::file_status st = fs::symlink_status(target, ec);
        if (fs::exists(st)) {
            if (!options.overwrite) {
                err = "'" + fromPath(target) + "' exists (pass overwrite: true to replace files)";
                return false;
            }
            if (fs::is_directory(st)) {
                err = "'" + fromPath(target) + "' is a folder";
                return false;
            }
            // A link is replaced, never written through.
            if (fs::is_symlink(st)) fs::remove(target, ec);
        }
        auto stream = archive.open(i, err);
        if (!stream) return false;
        std::ofstream out(target, std::ios::binary | std::ios::trunc);
        bool ok = static_cast<bool>(out);
        if (!ok) err = "cannot write '" + fromPath(target) + "'";
        while (ok) {
            buf.clear();
            if (!stream->read(buf, 4 * kChunk, err)) {
                ok = false;
                break;
            }
            if (buf.empty()) break;
            out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
            if (!out) {
                err = "cannot write '" + fromPath(target) + "'";
                ok = false;
                break;
            }
            result.bytes += buf.size();
        }
        out.close();
        if (!ok) {
            fs::remove(target, ec);  // half a file is worse than none
            return false;
        }
#ifndef _WIN32
        if (e.mode & 0111u) fs::permissions(target, fs::perms(e.mode & 0777u), ec);
#endif
        if (e.hasTime) setFileTime(target, e.mtimeMs);
        ++result.files;
    }
    return true;
}

// ---- gzip --------------------------------------------------------------------

std::vector<uint8_t> gzipBytes(const uint8_t* data, size_t n, int level) {
    std::vector<uint8_t> out = {0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 255};
    mz_stream strm{};
    if (mz_deflateInit2(&strm, std::clamp(level, 0, 9), MZ_DEFLATED, -MZ_DEFAULT_WINDOW_BITS, 9,
                        MZ_DEFAULT_STRATEGY) != MZ_OK)
        return {};
    std::vector<uint8_t> buf(kChunk);
    size_t at = 0;
    for (;;) {
        if (strm.avail_in == 0 && at < n) {
            const size_t piece = std::min<size_t>(n - at, size_t{1} << 30);
            strm.next_in = data + at;
            strm.avail_in = static_cast<unsigned int>(piece);
            at += piece;
        }
        strm.next_out = buf.data();
        strm.avail_out = static_cast<unsigned int>(buf.size());
        const int rc = mz_deflate(&strm, at >= n ? MZ_FINISH : MZ_NO_FLUSH);
        out.insert(out.end(), buf.data(), buf.data() + (buf.size() - strm.avail_out));
        if (rc == MZ_STREAM_END || (rc != MZ_OK && rc != MZ_BUF_ERROR)) break;
    }
    mz_deflateEnd(&strm);
    const uint32_t tail[2] = {static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, data, n)), static_cast<uint32_t>(n)};
    for (const uint32_t v : tail)
        for (int b = 0; b < 32; b += 8) out.push_back(static_cast<uint8_t>(v >> b));
    return out;
}

bool gunzipBytes(const uint8_t* data, size_t n, uint64_t maxBytes, std::vector<uint8_t>& out, std::string& err) {
    size_t at = 0;
    bool any = false;
    while (at < n) {
        if (n - at < 18 || data[at] != 0x1F || data[at + 1] != 0x8B || data[at + 2] != 8) {
            // Zeroes after the last member are padding (a tape's blocks).
            if (any && std::all_of(data + at, data + n, [](uint8_t b) { return b == 0; })) return true;
            err = any ? "there is something other than gzip data after the first member" : "this is not gzip data";
            return false;
        }
        const uint8_t flags = data[at + 3];
        size_t p = at + 10;
        const auto skipText = [&] {
            while (p < n && data[p]) ++p;
            ++p;
        };
        if (flags & 4) p += p + 2 <= n ? 2u + (data[p] | (data[p + 1] << 8)) : n;
        if (flags & 8) skipText();
        if (flags & 16) skipText();
        if (flags & 2) p += 2;
        if (p >= n) {
            err = "the gzip header is cut short";
            return false;
        }
        mz_stream strm{};
        if (mz_inflateInit2(&strm, -MZ_DEFAULT_WINDOW_BITS) != MZ_OK) {
            err = "out of memory";
            return false;
        }
        const size_t start = out.size();
        size_t fed = p;
        int rc = MZ_OK;
        while (rc != MZ_STREAM_END) {
            if (strm.avail_in == 0 && fed < n) {
                const size_t piece = std::min<size_t>(n - fed, size_t{1} << 30);
                strm.next_in = data + fed;
                strm.avail_in = static_cast<unsigned int>(piece);
                fed += piece;
            }
            const size_t from = out.size();
            if (from >= maxBytes) {
                mz_inflateEnd(&strm);
                err = "the gzip data expands past " + std::to_string(maxBytes) + " bytes";
                return false;
            }
            const size_t room = static_cast<size_t>(std::min<uint64_t>(maxBytes - from, 4 * kChunk));
            out.resize(from + room);
            strm.next_out = out.data() + from;
            strm.avail_out = static_cast<unsigned int>(room);
            rc = mz_inflate(&strm, MZ_NO_FLUSH);
            const size_t got = room - strm.avail_out;
            out.resize(from + got);
            if (rc != MZ_STREAM_END && (got == 0 && (rc != MZ_OK || (strm.avail_in == 0 && fed >= n)))) {
                mz_inflateEnd(&strm);
                err = "the gzip data is damaged or cut short";
                return false;
            }
        }
        p = fed - strm.avail_in;
        mz_inflateEnd(&strm);
        if (n - p < 8) {
            err = "the gzip data is cut short";
            return false;
        }
        const auto le32 = [&](size_t o) {
            return uint32_t{data[o]} | (uint32_t{data[o + 1]} << 8) | (uint32_t{data[o + 2]} << 16) |
                   (uint32_t{data[o + 3]} << 24);
        };
        const size_t made = out.size() - start;
        if (le32(p) != static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, out.data() + start, made)) ||
            le32(p + 4) != static_cast<uint32_t>(made)) {
            err = "the gzip data does not match its checksum";
            return false;
        }
        at = p + 8;
        any = true;
    }
    if (!any) err = "this is not gzip data";
    return any;
}

}  // namespace bro::office
