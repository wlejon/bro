#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::video {

/// What a container is read from. Driven from one thread at a time.
class MediaBytes {
public:
    virtual ~MediaBytes() = default;
    virtual uint64_t size() const = 0;
    /// All `n` bytes from `at`, or false and nothing to rely on.
    virtual bool read(uint64_t at, void* into, size_t n) = 0;
};

/// A file's; null when it cannot be opened.
std::unique_ptr<MediaBytes> openMediaBytes(const std::string& path);

/// Bytes in memory that lie at `at` of a stream whose earlier ones are gone.
class MemoryBytes final : public MediaBytes {
public:
    explicit MemoryBytes(std::vector<uint8_t> bytes, uint64_t at = 0) : bytes_(std::move(bytes)), at_(at) {}
    uint64_t size() const override { return at_ + bytes_.size(); }
    bool read(uint64_t at, void* into, size_t n) override;

private:
    std::vector<uint8_t> bytes_;
    uint64_t at_ = 0;
};

struct CloseFile {
    void operator()(std::FILE* f) const { std::fclose(f); }
};
using FileHandle = std::unique_ptr<std::FILE, CloseFile>;

/// What a container is written to: a file, or memory that is taken from it as it grows.
class MediaOut {
public:
    /// From here on into this file, emptied.
    bool open(const std::string& path);

    void write(const uint8_t* data, size_t n);
    void write(const std::vector<uint8_t>& bytes) { write(bytes.data(), bytes.size()); }
    /// Over what is there, none of which has been taken.
    void rewrite(uint64_t at, const std::vector<uint8_t>& bytes);
    /// Moves everything from `at` on `n` bytes further; what is between is to be rewritten.
    void makeRoom(uint64_t at, uint64_t n);

    /// How much has been written, taken or not.
    uint64_t size() const { return size_; }
    /// False once a write failed.
    bool ok() const { return ok_; }
    bool isFile() const { return file_ != nullptr; }
    /// What memory holds, and forgets.
    std::vector<uint8_t> take();
    /// Closes the file. False when something did not reach it.
    bool close();

private:
    bool seek(uint64_t at);

    FileHandle file_;
    std::vector<uint8_t> memory_;
    uint64_t taken_ = 0;       // bytes of the memory's start that were taken
    uint64_t size_ = 0;
    bool atEnd_ = true;        // where the file stands
    bool ok_ = true;
};

} // namespace bro::video
