#include "video/media_bytes.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <sys/types.h>
#endif

namespace bro::video {

namespace {

constexpr size_t kWindow = 64 * 1024;
constexpr size_t kMoved = 1024 * 1024;

std::filesystem::path pathOf(const std::string& utf8) {
    return std::filesystem::path(reinterpret_cast<const char8_t*>(utf8.c_str()));
}

FileHandle openFile(const std::string& path, bool write) {
#ifdef _WIN32
    if (write) return FileHandle(_wfopen(pathOf(path).c_str(), L"w+b"));
    // One that is only read can be renamed, moved or deleted meanwhile, as elsewhere; the C runtime's own files cannot.
    const HANDLE file = CreateFileW(pathOf(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return FileHandle(nullptr);
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(file), _O_RDONLY | _O_BINARY);
    if (fd < 0) { CloseHandle(file); return FileHandle(nullptr); }
    std::FILE* const f = _fdopen(fd, "rb");
    if (!f) _close(fd);
    return FileHandle(f);
#else
    return FileHandle(std::fopen(path.c_str(), write ? "w+b" : "rb"));
#endif
}

bool seekFile(std::FILE* f, uint64_t at) {
#ifdef _WIN32
    return _fseeki64(f, static_cast<__int64>(at), SEEK_SET) == 0;
#else
    return fseeko(f, static_cast<off_t>(at), SEEK_SET) == 0;
#endif
}

/// Small reads come from a window of the file, so walking a container's
/// headers is not a disk access for each.
class FileBytes final : public MediaBytes {
public:
    FileBytes(FileHandle file, uint64_t size) : file_(std::move(file)), size_(size) {}

    uint64_t size() const override { return size_; }

    bool read(uint64_t at, void* into, size_t n) override {
        if (at > size_ || n > size_ - at) return false;
        if (n == 0) return true;
        if (n >= kWindow) return seekFile(file_.get(), at) && std::fread(into, 1, n, file_.get()) == n;
        if (at < windowAt_ || at + n > windowAt_ + window_.size()) {
            window_.resize(static_cast<size_t>(std::min<uint64_t>(kWindow, size_ - at)));
            windowAt_ = at;
            if (!seekFile(file_.get(), at) || std::fread(window_.data(), 1, window_.size(), file_.get()) != window_.size()) {
                window_.clear();
                return false;
            }
        }
        std::memcpy(into, window_.data() + (at - windowAt_), n);
        return true;
    }

private:
    FileHandle file_;
    uint64_t size_ = 0;
    std::vector<uint8_t> window_;
    uint64_t windowAt_ = 0;
};

} // namespace

std::unique_ptr<MediaBytes> openMediaBytes(const std::string& path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(pathOf(path), ec) || ec) return nullptr;
    const auto size = std::filesystem::file_size(pathOf(path), ec);
    if (ec) return nullptr;
    FileHandle file = openFile(path, false);
    if (!file) return nullptr;
    return std::make_unique<FileBytes>(std::move(file), size);
}

bool MemoryBytes::read(uint64_t at, void* into, size_t n) {
    if (at < at_ || at > size() || n > size() - at) return false;
    if (n) std::memcpy(into, bytes_.data() + (at - at_), n);
    return true;
}

bool MediaOut::open(const std::string& path) {
    file_ = openFile(path, true);
    size_ = 0;
    atEnd_ = ok_ = true;
    return file_ != nullptr;
}

bool MediaOut::seek(uint64_t at) {
    if (!seekFile(file_.get(), at)) ok_ = false;
    return ok_;
}

void MediaOut::write(const uint8_t* data, size_t n) {
    if (n == 0) return;
    if (!file_) {
        memory_.insert(memory_.end(), data, data + n);
    } else {
        if (!atEnd_ && !seek(size_)) return;
        atEnd_ = true;
        if (std::fwrite(data, 1, n, file_.get()) != n) ok_ = false;
    }
    size_ += n;
}

void MediaOut::rewrite(uint64_t at, const std::vector<uint8_t>& bytes) {
    if (bytes.empty()) return;
    if (at < taken_ || at > size_ || bytes.size() > size_ - at) {
        ok_ = false;
        return;
    }
    if (!file_) {
        std::memcpy(memory_.data() + (at - taken_), bytes.data(), bytes.size());
        return;
    }
    atEnd_ = false;
    if (seek(at) && std::fwrite(bytes.data(), 1, bytes.size(), file_.get()) != bytes.size()) ok_ = false;
}

void MediaOut::makeRoom(uint64_t at, uint64_t n) {
    if (at < taken_ || at > size_) {
        ok_ = false;
        return;
    }
    if (!file_) {
        memory_.insert(memory_.begin() + static_cast<std::ptrdiff_t>(at - taken_), static_cast<size_t>(n), uint8_t{0});
        size_ += n;
        return;
    }
    // From the end backwards, so nothing is written over before it was read.
    std::vector<uint8_t> part;
    for (uint64_t end = size_; end > at && ok_;) {
        part.resize(static_cast<size_t>(std::min<uint64_t>(kMoved, end - at)));
        end -= part.size();
        if (!seek(end)) break;
        if (std::fread(part.data(), 1, part.size(), file_.get()) != part.size()) ok_ = false;
        if (!ok_ || !seek(end + n)) break;
        if (std::fwrite(part.data(), 1, part.size(), file_.get()) != part.size()) ok_ = false;
    }
    atEnd_ = false;
    size_ += n;
}

std::vector<uint8_t> MediaOut::take() {
    taken_ += memory_.size();
    return std::exchange(memory_, {});
}

bool MediaOut::close() {
    if (std::FILE* f = file_.release())
        if (std::fclose(f) != 0) ok_ = false;
    return ok_;
}

} // namespace bro::video
