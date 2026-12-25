#pragma once

// Archives read and written natively: zip (stored and deflate, zip64) and tar
// (ustar with pax and GNU long names), over a file or bytes in memory. Every
// size an archive declares is checked against ArchiveLimits before anything is
// decompressed, and an entry that then yields more than it declared, or another
// checksum, is an error.

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::office {

// ---- bytes in ----------------------------------------------------------------

class ByteSource {
public:
    virtual ~ByteSource() = default;
    virtual uint64_t size() const = 0;
    /// Exactly `n` bytes at `offset`; false when they are not there.
    virtual bool read(uint64_t offset, uint8_t* dst, size_t n) = 0;
};

std::unique_ptr<ByteSource> memorySource(std::vector<uint8_t> bytes);
/// Null (and `err`) when the file does not open. `path` is UTF-8.
std::unique_ptr<ByteSource> fileSource(const std::string& path, std::string& err);

// ---- bytes out ---------------------------------------------------------------

/// Appended to, and written over behind the end (an entry's header is completed
/// once its sizes are known): a file, or memory that is taken away in pieces.
class ByteSink {
public:
    virtual ~ByteSink() = default;
    virtual bool write(const uint8_t* data, size_t n) = 0;
    virtual bool patch(uint64_t offset, const uint8_t* data, size_t n) = 0;
    virtual bool close() = 0;
    /// What memory holds so far, which it then forgets; a file has none.
    virtual std::vector<uint8_t> take() { return {}; }
    uint64_t tell() const { return at_; }

protected:
    uint64_t at_ = 0;
};

std::unique_ptr<ByteSink> memorySink();
std::unique_ptr<ByteSink> fileSink(const std::string& path, std::string& err);

// ---- reading -----------------------------------------------------------------

struct ArchiveLimits {
    uint64_t maxEntries = 1'000'000;
    uint64_t maxEntryBytes = uint64_t{4} << 30;
    uint64_t maxTotalBytes = uint64_t{16} << 30;
    /// Decompressed bytes for each compressed one, asked of entries over 64 MiB.
    double maxRatio = 200.0;
};

struct ArchiveEntry {
    std::string name;  // UTF-8, `/` between folders, a folder's ends in `/`
    uint64_t size = 0;
    uint64_t compressedSize = 0;
    uint64_t offset = 0;  // zip: the local header; tar: the data
    uint32_t crc = 0;
    uint16_t method = 0;  // 0 stored, 8 deflate
    int64_t mtimeMs = 0;  // since 1970, UTC
    bool hasTime = false;
    bool directory = false;
    bool encrypted = false;
    bool symlink = false;
    uint32_t mode = 0;  // Unix permission bits, 0 when the archive has none
    std::string comment;
    std::string linkTarget;
};

/// One entry's contents, a piece at a time.
class EntryStream {
public:
    virtual ~EntryStream() = default;
    /// Appends up to `want` bytes to `out`; none appended is the end, by which
    /// the size and checksum were verified. False and `err` on bad data.
    virtual bool read(std::vector<uint8_t>& out, size_t want, std::string& err) = 0;
};

class Archive {
public:
    virtual ~Archive() = default;
    virtual const char* format() const = 0;
    virtual std::unique_ptr<EntryStream> open(size_t index, std::string& err) = 0;

    const std::vector<ArchiveEntry>& entries() const { return entries_; }
    const std::string& comment() const { return comment_; }
    const ArchiveLimits& limits() const { return limits_; }
    /// The last entry of a name, or -1.
    int64_t find(const std::string& name) const;
    bool readAll(size_t index, std::vector<uint8_t>& out, std::string& err);

protected:
    /// The entry's declared size against the limits; "" when within them.
    std::string refuseSize(const ArchiveEntry& e) const;
    void indexNames();

    std::vector<ArchiveEntry> entries_;
    std::unordered_map<std::string, size_t> byName_;
    std::string comment_;
    ArchiveLimits limits_;
};

/// Opens a zip, a tar or a gzipped tar, told apart by their first bytes. Null
/// and `err` when it is none of them or is damaged.
std::unique_ptr<Archive> openArchive(std::unique_ptr<ByteSource> source, const ArchiveLimits& limits,
                                     std::string& err);
std::unique_ptr<Archive> openZip(std::unique_ptr<ByteSource> source, const ArchiveLimits& limits, std::string& err);
std::unique_ptr<Archive> openTar(std::unique_ptr<ByteSource> source, const ArchiveLimits& limits, std::string& err);

/// Why an entry's name may not be a path below a folder ("" when it may):
/// absolute, a drive, `..`, a NUL, and on Windows a name the system reads as
/// something else (a stream, a device, a trailing dot).
std::string unsafeEntryName(std::string_view name);

struct ExtractOptions {
    bool overwrite = false;
    /// The entries to write; empty for all of them.
    std::vector<size_t> only;
    bool all = true;
};
struct ExtractResult {
    uint64_t files = 0;
    uint64_t directories = 0;
    uint64_t bytes = 0;
};
/// Writes entries below `dir` (UTF-8). Nothing is written when any chosen entry
/// has an unsafe name, is a link, or the total is over the limits; a folder
/// inside `dir` that is a link leading out of it is refused as it is met.
bool extractArchive(Archive& archive, const std::string& dir, const ExtractOptions& options, ExtractResult& result,
                    std::string& err);

// ---- writing -----------------------------------------------------------------

struct NewEntry {
    std::string name;
    int64_t mtimeMs = 0;
    bool hasTime = false;  // without one the entry is dated now
    int level = 6;         // 0 stores
    uint32_t mode = 0;
    std::string comment;
    bool directory = false;
    bool sizeKnown = false;
    uint64_t size = 0;  // when known
};

class ArchiveWriter {
public:
    virtual ~ArchiveWriter() = default;
    virtual bool begin(const NewEntry& entry, std::string& err) = 0;
    virtual bool write(const uint8_t* data, size_t n, std::string& err) = 0;
    virtual bool end(std::string& err) = 0;
    /// Writes what ends the archive and closes the sink.
    virtual bool finish(const std::string& comment, std::string& err) = 0;
    virtual ByteSink& sink() = 0;
    bool entryOpen() const { return open_; }

protected:
    bool open_ = false;
};

std::unique_ptr<ArchiveWriter> zipWriter(std::unique_ptr<ByteSink> sink);
std::unique_ptr<ArchiveWriter> tarWriter(std::unique_ptr<ByteSink> sink, bool gzip, int level);

// ---- gzip and shared helpers -------------------------------------------------

std::vector<uint8_t> gzipBytes(const uint8_t* data, size_t n, int level);
/// Every member of a gzip file, one after another.
bool gunzipBytes(const uint8_t* data, size_t n, uint64_t maxBytes, std::vector<uint8_t>& out, std::string& err);

bool isUtf8(std::string_view s);
std::string cp437ToUtf8(std::string_view s);

}  // namespace bro::office
