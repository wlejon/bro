#include "pdf/read/file.h"

#include <fstream>
#include <mutex>
#include <system_error>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace bro::pdf::read {

namespace {

namespace fs = std::filesystem;

constexpr uintmax_t kMappedFrom = uintmax_t{32} << 20;

/// Files moved aside while they were mapped, to be deleted.
struct Aside {
    std::mutex mutex;
    std::vector<fs::path> files;
};

Aside& aside() {
    static Aside* const all = new Aside;   // mappings may outlive what is static
    return *all;
}

void sweep() {
    Aside& a = aside();
    const std::lock_guard lock(a.mutex);
    std::erase_if(a.files, [](const fs::path& p) {
        std::error_code ec;
        fs::remove(p, ec);
        return !ec;
    });
}

#ifdef _WIN32

/// False where it cannot be mapped, or had better not be: a disk that may be
/// taken away takes the program with it.
bool map(const fs::path& path, FileBytes& out) {
    std::error_code ec;
    const fs::path root = fs::absolute(path, ec).root_path();
    if (ec || GetDriveTypeW(root.c_str()) != DRIVE_FIXED) return false;
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    const HANDLE mapping = GetFileSizeEx(file, &size) && size.QuadPart > 0 ? CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr) : nullptr;
    const void* const at = mapping ? MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, static_cast<SIZE_T>(size.QuadPart)) : nullptr;
    if (mapping) CloseHandle(mapping);
    CloseHandle(file);
    if (!at) return false;
    out.keep = std::shared_ptr<const void>(at, [](const void* p) {
        UnmapViewOfFile(p);
        sweep();
    });
    out.bytes = {static_cast<const uint8_t*>(at), static_cast<size_t>(size.QuadPart)};
    return true;
}

#else

bool map(const fs::path& path, FileBytes& out) {
    const int file = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (file < 0) return false;
    struct stat st {};
    void* at = MAP_FAILED;
    if (::fstat(file, &st) == 0 && st.st_size > 0) at = ::mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ, MAP_PRIVATE, file, 0);
    ::close(file);
    if (at == MAP_FAILED) return false;
    const size_t size = static_cast<size_t>(st.st_size);
    out.keep = std::shared_ptr<const void>(at, [size](const void* p) { ::munmap(const_cast<void*>(p), size); });
    out.bytes = {static_cast<const uint8_t*>(at), size};
    return true;
}

#endif

} // namespace

bool openFile(const fs::path& path, uintmax_t largest, FileBytes& out, std::string& why) {
    std::error_code ec;
    const uintmax_t size = fs::file_size(path, ec);
    if (ec) {
        why = "it cannot be read";
        return false;
    }
    if (size > largest) {
        why = "it is larger than " + std::to_string(largest >> 30) + " GB";
        return false;
    }
    if (size >= kMappedFrom && map(path, out)) {
        if (out.bytes.size() <= largest) return true;
        out = {};   // it has grown since
    }
    auto own = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(size));
    std::ifstream in(path, std::ios::binary);
    if (!in || (size && !in.read(reinterpret_cast<char*>(own->data()), static_cast<std::streamsize>(size)))) {
        why = "it cannot be read";
        return false;
    }
    out.bytes = {own->data(), own->size()};
    out.keep = std::move(own);
    return true;
}

bool replaceFile(const fs::path& made, const fs::path& path) {
    std::error_code ec;
    fs::rename(made, path, ec);
    if (!ec) return true;
    std::error_code ignored;
#ifdef _WIN32
    for (int i = 0; i < 100; ++i) {
        fs::path old = path;
        old += ".old" + std::to_string(i);
        if (fs::exists(old, ignored)) continue;
        fs::rename(path, old, ec);
        if (ec) break;
        fs::rename(made, path, ec);
        if (ec) {
            fs::rename(old, path, ignored);
            break;
        }
        {
            const std::lock_guard lock(aside().mutex);
            aside().files.push_back(old);
        }
        sweep();
        return true;
    }
#endif
    fs::remove(made, ignored);
    return false;
}

} // namespace bro::pdf::read
