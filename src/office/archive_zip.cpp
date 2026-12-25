// Zip (APPNOTE 6.3): the reader over a file's central directory, and the writer.

#include "office/archive.h"

#include "miniz.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>
#include <unordered_set>

namespace bro::office {

namespace {

constexpr size_t kChunk = 64 * 1024;
constexpr uint32_t kMax32 = 0xFFFFFFFFu;

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) {
    return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24);
}
uint64_t le64(const uint8_t* p) { return uint64_t{le32(p)} | (uint64_t{le32(p + 4)} << 32); }

void put16(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(static_cast<uint8_t>(v));
    b.push_back(static_cast<uint8_t>(v >> 8));
}
void put32(std::vector<uint8_t>& b, uint32_t v) {
    put16(b, v & 0xFFFFu);
    put16(b, v >> 16);
}
void put64(std::vector<uint8_t>& b, uint64_t v) {
    put32(b, static_cast<uint32_t>(v));
    put32(b, static_cast<uint32_t>(v >> 32));
}
void putText(std::vector<uint8_t>& b, std::string_view s) { b.insert(b.end(), s.begin(), s.end()); }

// A DOS date and time is the writer's wall clock, to two seconds.
int64_t dosToMs(uint16_t date, uint16_t time) {
    std::tm t{};
    t.tm_year = (date >> 9) + 80;
    t.tm_mon = ((date >> 5) & 15) - 1;
    t.tm_mday = date & 31;
    t.tm_hour = time >> 11;
    t.tm_min = (time >> 5) & 63;
    t.tm_sec = (time & 31) * 2;
    t.tm_isdst = -1;
    const std::time_t s = std::mktime(&t);
    return s == static_cast<std::time_t>(-1) ? 0 : static_cast<int64_t>(s) * 1000;
}

void msToDos(int64_t ms, uint16_t& date, uint16_t& time) {
    const std::time_t s = static_cast<std::time_t>(ms / 1000);
    std::tm t{};
#ifdef _WIN32
    const bool ok = localtime_s(&t, &s) == 0;
#else
    const bool ok = localtime_r(&s, &t) != nullptr;
#endif
    if (!ok || t.tm_year < 80) {  // before 1980-01-01, the first date there is
        date = (1 << 5) | 1;
        time = 0;
        return;
    }
    const int year = std::min(t.tm_year - 80, 127);
    date = static_cast<uint16_t>((year << 9) | ((t.tm_mon + 1) << 5) | t.tm_mday);
    time = static_cast<uint16_t>((t.tm_hour << 11) | (t.tm_min << 5) | (std::min(t.tm_sec, 59) / 2));
}

// ---- entries read ------------------------------------------------------------

class ZipStream final : public EntryStream {
public:
    ZipStream(ByteSource& source, const ArchiveEntry& e, uint64_t dataAt)
        : source_(source), name_(e.name), crcWanted_(e.crc), size_(e.size), at_(dataAt), left_(e.compressedSize),
          deflated_(e.method == 8) {
        if (deflated_) live_ = mz_inflateInit2(&strm_, -MZ_DEFAULT_WINDOW_BITS) == MZ_OK;
        in_.resize(kChunk);
    }
    ~ZipStream() override {
        if (live_) mz_inflateEnd(&strm_);
    }
    ZipStream(const ZipStream&) = delete;
    ZipStream& operator=(const ZipStream&) = delete;

    bool read(std::vector<uint8_t>& out, size_t want, std::string& err) override {
        if (failed_) return fail(err, "failed before");
        const size_t base = out.size();
        while (!done_ && out.size() - base < want) {
            const size_t at = out.size();
            const size_t room = std::min<size_t>(want - (at - base), 256 * 1024);
            if (!deflated_) {
                const size_t n = static_cast<size_t>(std::min<uint64_t>(room, left_));
                out.resize(at + n);
                if (n && !source_.read(at_, out.data() + at, n)) return fail(err, "is cut short");
                at_ += n;
                left_ -= n;
                if (!account(out.data() + at, n)) return fail(err, "is longer than it says");
                done_ = left_ == 0;
            } else {
                if (!live_) return fail(err, "cannot be read (out of memory)");
                if (strm_.avail_in == 0 && left_ > 0) {
                    const size_t n = static_cast<size_t>(std::min<uint64_t>(in_.size(), left_));
                    if (!source_.read(at_, in_.data(), n)) return fail(err, "is cut short");
                    at_ += n;
                    left_ -= n;
                    strm_.next_in = in_.data();
                    strm_.avail_in = static_cast<unsigned int>(n);
                }
                out.resize(at + room);
                strm_.next_out = out.data() + at;
                strm_.avail_out = static_cast<unsigned int>(room);
                const int rc = mz_inflate(&strm_, MZ_NO_FLUSH);
                const size_t got = room - strm_.avail_out;
                out.resize(at + got);
                if (!account(out.data() + at, got)) return fail(err, "is longer than it says");
                if (rc == MZ_STREAM_END) {
                    done_ = true;
                } else if ((rc != MZ_OK && rc != MZ_BUF_ERROR) || (got == 0 && strm_.avail_in == 0 && left_ == 0)) {
                    return fail(err, "holds damaged data");
                }
            }
            if (done_) {
                if (made_ != size_) return fail(err, "is shorter than it says");
                if (crc_ != crcWanted_) return fail(err, "does not match its checksum");
            }
        }
        return true;
    }

private:
    bool account(const uint8_t* data, size_t n) {
        made_ += n;
        if (n) crc_ = static_cast<uint32_t>(mz_crc32(crc_, data, n));
        return made_ <= size_;
    }
    bool fail(std::string& err, const char* why) {
        failed_ = true;
        err = "'" + name_ + "' " + why;
        return false;
    }

    ByteSource& source_;
    std::string name_;
    uint32_t crcWanted_;
    uint64_t size_;
    uint64_t at_;
    uint64_t left_;
    bool deflated_;
    bool live_ = false;
    bool done_ = false;
    bool failed_ = false;
    uint32_t crc_ = MZ_CRC32_INIT;
    uint64_t made_ = 0;
    mz_stream strm_{};
    std::vector<uint8_t> in_;
};

class ZipArchive final : public Archive {
public:
    const char* format() const override { return "zip"; }

    bool load(std::unique_ptr<ByteSource> source, const ArchiveLimits& limits, std::string& err) {
        source_ = std::move(source);
        limits_ = limits;
        const uint64_t size = source_->size();
        err = "this is not a zip file (it has no end record)";
        if (size < 22) return false;

        // The end record: the last one whose comment reaches no further than the file.
        const size_t tailLen = static_cast<size_t>(std::min<uint64_t>(size, 22 + 65535));
        std::vector<uint8_t> tail(tailLen);
        if (!source_->read(size - tailLen, tail.data(), tailLen)) return false;
        size_t end = tailLen;
        for (size_t i = tailLen - 22 + 1; i-- > 0;) {
            if (le32(&tail[i]) == 0x06054B50u && i + 22 + le16(&tail[i + 20]) <= tailLen) {
                end = i;
                break;
            }
        }
        if (end == tailLen) return false;
        const uint8_t* e = &tail[end];
        const uint64_t endAt = size - tailLen + end;
        uint64_t count = le16(e + 10);
        uint64_t dirSize = le32(e + 12);
        uint64_t dirAt = le32(e + 16);
        uint64_t dirEnd = endAt;
        comment_.assign(reinterpret_cast<const char*>(e + 22), le16(e + 20));
        if (!isUtf8(comment_)) comment_ = cp437ToUtf8(comment_);
        if (le16(e + 4) != le16(e + 6) && le16(e + 4) != 0xFFFF) {
            err = "zip files in several parts are not read";
            return false;
        }
        uint8_t loc[20];
        if (endAt >= 20 && source_->read(endAt - 20, loc, 20) && le32(loc) == 0x07064B50u) {
            uint8_t e64[56];
            uint64_t at = le64(loc + 8);
            // With something put in front of the archive the record is right before its locator.
            if (!(source_->read(at, e64, 56) && le32(e64) == 0x06064B50u)) {
                if (endAt < 76) return false;
                at = endAt - 76;
                if (!source_->read(at, e64, 56) || le32(e64) != 0x06064B50u) {
                    err = "the zip64 end record is damaged";
                    return false;
                }
            }
            count = le64(e64 + 32);
            dirSize = le64(e64 + 40);
            dirAt = le64(e64 + 48);
            dirEnd = at;
        }
        err = "the zip file's directory is damaged";
        if (dirSize > dirEnd || dirAt > dirEnd - dirSize) return false;
        const uint64_t base = dirEnd - dirSize - dirAt;  // bytes in front of the archive
        if (count > limits_.maxEntries || dirSize / 46 < count) {
            if (count > limits_.maxEntries) err = "the zip file has more than maxEntries entries";
            return false;
        }
        std::vector<uint8_t> dir(static_cast<size_t>(dirSize));
        if (!source_->read(base + dirAt, dir.data(), dir.size())) return false;

        entries_.reserve(static_cast<size_t>(count));
        size_t p = 0;
        for (uint64_t i = 0; i < count; ++i) {
            if (dir.size() - p < 46 || le32(&dir[p]) != 0x02014B50u) return false;
            const size_t nameLen = le16(&dir[p + 28]), extraLen = le16(&dir[p + 30]), noteLen = le16(&dir[p + 32]);
            if (dir.size() - p - 46 < nameLen + extraLen + noteLen) return false;
            ArchiveEntry en;
            if (!readEntry(&dir[p], nameLen, extraLen, noteLen, en)) return false;
            en.offset += base;
            entries_.push_back(std::move(en));
            p += 46 + nameLen + extraLen + noteLen;
        }
        if (!checkOverlap(base + dirAt, err)) return false;
        indexNames();
        err.clear();
        return true;
    }

    std::unique_ptr<EntryStream> open(size_t index, std::string& err) override {
        if (index >= entries_.size()) {
            err = "no such entry";
            return nullptr;
        }
        const ArchiveEntry& e = entries_[index];
        if (e.encrypted) {
            err = "'" + e.name + "' is encrypted";
            return nullptr;
        }
        if (e.method != 0 && e.method != 8) {
            err = "'" + e.name + "' uses compression method " + std::to_string(e.method) +
                  "; stored and deflate are the ones read";
            return nullptr;
        }
        if (err = refuseSize(e); !err.empty()) return nullptr;
        uint8_t local[30];
        if (!source_->read(e.offset, local, 30) || le32(local) != 0x04034B50u || le16(local + 8) != e.method ||
            (e.method == 0 && e.size != e.compressedSize)) {
            err = "'" + e.name + "' has a damaged header";
            return nullptr;
        }
        const uint64_t data = e.offset + 30 + le16(local + 26) + le16(local + 28);
        if (data > source_->size() || e.compressedSize > source_->size() - data) {
            err = "'" + e.name + "' is cut short";
            return nullptr;
        }
        return std::make_unique<ZipStream>(*source_, e, data);
    }

private:
    static bool readEntry(const uint8_t* h, size_t nameLen, size_t extraLen, size_t noteLen, ArchiveEntry& e) {
        const uint16_t flags = le16(h + 8);
        e.method = le16(h + 10);
        e.crc = le32(h + 16);
        e.compressedSize = le32(h + 20);
        e.size = le32(h + 24);
        e.offset = le32(h + 42);
        e.encrypted = (flags & 1) != 0;
        const std::string_view rawName(reinterpret_cast<const char*>(h + 46), nameLen);
        const std::string_view note(reinterpret_cast<const char*>(h + 46 + nameLen + extraLen), noteLen);
        // Names without the UTF-8 flag are code page 437 by the specification
        // and UTF-8 from the many writers that forget it.
        const auto text = [&](std::string_view s) { return isUtf8(s) ? std::string(s) : cp437ToUtf8(s); };
        e.name = text(rawName);
        e.comment = text(note);

        const uint8_t* x = h + 46 + nameLen;
        size_t left = extraLen;
        while (left >= 4) {
            const uint16_t id = le16(x);
            const size_t len = le16(x + 2);
            if (len > left - 4) break;
            const uint8_t* d = x + 4;
            if (id == 0x0001) {
                size_t o = 0;
                const auto wide = [&](uint64_t& v) {
                    if (v != kMax32) return true;
                    if (o + 8 > len) return false;
                    v = le64(d + o);
                    o += 8;
                    return true;
                };
                if (!wide(e.size) || !wide(e.compressedSize) || !wide(e.offset)) return false;
            } else if (id == 0x5455 && len >= 5 && (d[0] & 1)) {
                e.mtimeMs = int64_t{static_cast<int32_t>(le32(d + 1))} * 1000;
                e.hasTime = true;
            } else if (id == 0x000A && len >= 32 && le16(d + 4) == 1 && le16(d + 6) >= 24 && !e.hasTime) {
                e.mtimeMs = static_cast<int64_t>(le64(d + 8) / 10000) - 11644473600000LL;  // NTFS, 100 ns since 1601
                e.hasTime = true;
            } else if (id == 0x7075 && len > 5 && d[0] == 1 &&
                       le32(d + 1) == mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const uint8_t*>(rawName.data()), nameLen)) {
                const std::string_view u(reinterpret_cast<const char*>(d + 5), len - 5);
                if (isUtf8(u)) e.name = std::string(u);
            }
            x += 4 + len;
            left -= 4 + len;
        }
        if (!e.hasTime && le16(h + 14) != 0) {
            e.mtimeMs = dosToMs(le16(h + 14), le16(h + 12));
            e.hasTime = true;
        }
        const uint8_t host = h[5];
        const uint32_t external = le32(h + 38);
        if (host == 3 || host == 19) {
            const uint32_t mode = external >> 16;
            e.mode = mode & 07777u;
            e.symlink = (mode & 0170000u) == 0120000u;
        }
        // Windows' own zips of old separate folders with a backslash.
        if (host == 0 && e.name.find('/') == std::string::npos) std::replace(e.name.begin(), e.name.end(), '\\', '/');
        e.directory = (!e.name.empty() && e.name.back() == '/') || (host == 0 && (external & 0x10) && e.size == 0);
        if (e.directory && !e.name.empty() && e.name.back() != '/') e.name += '/';
        return true;
    }

    // Entries that share bytes are how a small file is made to expand without end.
    bool checkOverlap(uint64_t dirAt, std::string& err) const {
        std::vector<std::pair<uint64_t, uint64_t>> spans;
        spans.reserve(entries_.size());
        for (const ArchiveEntry& e : entries_) {
            if (e.offset > dirAt || e.compressedSize > dirAt - e.offset) return false;
            spans.emplace_back(e.offset, e.offset + 30 + e.compressedSize);
        }
        std::sort(spans.begin(), spans.end());
        for (size_t i = 1; i < spans.size(); ++i) {
            if (spans[i].first < spans[i - 1].second) {
                err = "entries of the zip file overlap: it looks like a zip bomb";
                return false;
            }
        }
        return true;
    }

    std::unique_ptr<ByteSource> source_;
};

// ---- the writer --------------------------------------------------------------

class ZipWriter final : public ArchiveWriter {
public:
    explicit ZipWriter(std::unique_ptr<ByteSink> sink) : sink_(std::move(sink)), buf_(kChunk) {}
    ~ZipWriter() override {
        if (live_) mz_deflateEnd(&strm_);
    }
    ZipWriter(const ZipWriter&) = delete;
    ZipWriter& operator=(const ZipWriter&) = delete;

    bool begin(const NewEntry& entry, std::string& err) override {
        if (open_) return fail(err, "the last entry has not ended");
        cur_ = Record{};
        cur_.name = entry.name;
        std::replace(cur_.name.begin(), cur_.name.end(), '\\', '/');
        if (entry.directory && !cur_.name.empty() && cur_.name.back() != '/') cur_.name += '/';
        if (const std::string why = unsafeEntryName(cur_.name); !why.empty())
            return fail(err, "'" + entry.name + "' is not a name for an entry: " + why);
        if (cur_.name.size() > 65535 || entry.comment.size() > 65535) return fail(err, "the entry's name is too long");
        if (!names_.insert(cur_.name).second) return fail(err, "there is already an entry '" + cur_.name + "'");
        cur_.comment = entry.comment;
        cur_.directory = !cur_.name.empty() && cur_.name.back() == '/';
        cur_.method = entry.level <= 0 || cur_.directory || (entry.sizeKnown && entry.size == 0) ? 0 : 8;
        cur_.offset = sink_->tell();
        cur_.mode = entry.mode ? entry.mode : cur_.directory ? 0755u : 0644u;
        cur_.stamped = entry.hasTime;
        const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::system_clock::now().time_since_epoch())
                                .count();
        cur_.mtimeMs = entry.hasTime ? entry.mtimeMs : now;
        if (cur_.mtimeMs / 1000 < INT32_MIN || cur_.mtimeMs / 1000 > INT32_MAX) cur_.stamped = false;
        msToDos(cur_.mtimeMs, cur_.date, cur_.time);
        // Room for 64-bit sizes unless the entry is known to need none.
        cur_.roomy = !cur_.directory && !(entry.sizeKnown && entry.size < 0xF0000000u);
        crc_ = MZ_CRC32_INIT;
        size_ = packed_ = 0;
        const std::vector<uint8_t> head = localHeader(false);
        if (!sink_->write(head.data(), head.size())) return fail(err, "cannot write the archive");
        if (cur_.method == 8) {
            strm_ = mz_stream{};
            live_ = mz_deflateInit2(&strm_, std::min(entry.level, 9), MZ_DEFLATED, -MZ_DEFAULT_WINDOW_BITS, 9,
                                    MZ_DEFAULT_STRATEGY) == MZ_OK;
            if (!live_) return fail(err, "out of memory");
        }
        open_ = true;
        return true;
    }

    bool write(const uint8_t* data, size_t n, std::string& err) override {
        if (!open_) return fail(err, "no entry is open");
        if (n && cur_.directory) return fail(err, "a folder holds no data");
        size_ += n;
        while (n > 0) {
            const size_t piece = std::min<size_t>(n, size_t{1} << 30);
            crc_ = static_cast<uint32_t>(mz_crc32(crc_, data, piece));
            if (cur_.method == 0) {
                packed_ += piece;
                if (!sink_->write(data, piece)) return fail(err, "cannot write the archive");
            } else {
                strm_.next_in = data;
                strm_.avail_in = static_cast<unsigned int>(piece);
                if (!pump(MZ_NO_FLUSH, err)) return false;
            }
            data += piece;
            n -= piece;
        }
        return true;
    }

    bool end(std::string& err) override {
        if (!open_) return fail(err, "no entry is open");
        if (cur_.method == 8) {
            strm_.next_in = nullptr;
            strm_.avail_in = 0;
            const bool ok = pump(MZ_FINISH, err);
            mz_deflateEnd(&strm_);
            live_ = false;
            if (!ok) return false;
        }
        open_ = false;
        if (!cur_.roomy && (size_ >= kMax32 || packed_ >= kMax32)) return fail(err, "the entry is larger than it said");
        cur_.crc = crc_;
        cur_.size = size_;
        cur_.packed = packed_;
        const std::vector<uint8_t> head = localHeader(true);
        if (!sink_->patch(cur_.offset, head.data(), head.size())) return fail(err, "cannot write the archive");
        records_.push_back(std::move(cur_));
        return true;
    }

    bool finish(const std::string& comment, std::string& err) override {
        if (open_ && !end(err)) return false;
        const uint64_t dirAt = sink_->tell();
        std::vector<uint8_t> b;
        for (const Record& r : records_) {
            directoryRecord(r, b);
            if (b.size() >= kChunk) {
                if (!sink_->write(b.data(), b.size())) return fail(err, "cannot write the archive");
                b.clear();
            }
        }
        if (!sink_->write(b.data(), b.size())) return fail(err, "cannot write the archive");
        b.clear();
        const uint64_t dirSize = sink_->tell() - dirAt;
        const uint64_t count = records_.size();
        if (count >= 0xFFFF || dirSize >= kMax32 || dirAt >= kMax32) {
            const uint64_t at = sink_->tell();
            put32(b, 0x06064B50u);
            put64(b, 44);
            put16(b, (3 << 8) | 45);
            put16(b, 45);
            put32(b, 0);
            put32(b, 0);
            put64(b, count);
            put64(b, count);
            put64(b, dirSize);
            put64(b, dirAt);
            put32(b, 0x07064B50u);
            put32(b, 0);
            put64(b, at);
            put32(b, 1);
        }
        const std::string note = comment.substr(0, 65535);
        put32(b, 0x06054B50u);
        put16(b, 0);
        put16(b, 0);
        put16(b, static_cast<uint32_t>(std::min<uint64_t>(count, 0xFFFF)));
        put16(b, static_cast<uint32_t>(std::min<uint64_t>(count, 0xFFFF)));
        put32(b, static_cast<uint32_t>(std::min<uint64_t>(dirSize, kMax32)));
        put32(b, static_cast<uint32_t>(std::min<uint64_t>(dirAt, kMax32)));
        put16(b, static_cast<uint32_t>(note.size()));
        putText(b, note);
        if (!sink_->write(b.data(), b.size()) || !sink_->close()) return fail(err, "cannot write the archive");
        return true;
    }

    ByteSink& sink() override { return *sink_; }

private:
    struct Record {
        std::string name;
        std::string comment;
        uint64_t offset = 0;
        uint64_t size = 0;
        uint64_t packed = 0;
        int64_t mtimeMs = 0;
        uint32_t crc = 0;
        uint32_t mode = 0;
        uint16_t method = 0;
        uint16_t date = 0;
        uint16_t time = 0;
        bool directory = false;
        bool roomy = false;
        bool stamped = false;
    };

    static bool fail(std::string& err, std::string why) {
        err = std::move(why);
        return false;
    }

    static uint32_t flagsOf(const Record& r) {
        const auto plain = [](const std::string& s) {
            return std::all_of(s.begin(), s.end(), [](char c) { return static_cast<uint8_t>(c) < 0x80; });
        };
        return plain(r.name) && plain(r.comment) ? 0u : 0x0800u;
    }
    static void stampExtra(const Record& r, std::vector<uint8_t>& b) {
        if (!r.stamped) return;
        put16(b, 0x5455);
        put16(b, 5);
        b.push_back(1);
        put32(b, static_cast<uint32_t>(static_cast<int32_t>(r.mtimeMs / 1000)));
    }

    // The same length before the sizes are known and after, so that it can be
    // written over: an entry that turned out not to need 64-bit sizes keeps the
    // room for them as an extra field of an id nobody reads.
    std::vector<uint8_t> localHeader(bool known) const {
        const bool wide = known && (cur_.size >= kMax32 || cur_.packed >= kMax32);
        std::vector<uint8_t> extra;
        if (cur_.roomy) {
            put16(extra, wide ? 0x0001u : 0x7262u);
            put16(extra, 16);
            put64(extra, wide ? cur_.size : 0);
            put64(extra, wide ? cur_.packed : 0);
        }
        stampExtra(cur_, extra);
        std::vector<uint8_t> b;
        put32(b, 0x04034B50u);
        put16(b, wide ? 45 : 20);
        put16(b, flagsOf(cur_));
        put16(b, cur_.method);
        put16(b, cur_.time);
        put16(b, cur_.date);
        put32(b, known ? cur_.crc : 0);
        put32(b, wide ? kMax32 : static_cast<uint32_t>(cur_.packed));
        put32(b, wide ? kMax32 : static_cast<uint32_t>(cur_.size));
        put16(b, static_cast<uint32_t>(cur_.name.size()));
        put16(b, static_cast<uint32_t>(extra.size()));
        putText(b, cur_.name);
        b.insert(b.end(), extra.begin(), extra.end());
        return b;
    }

    static void directoryRecord(const Record& r, std::vector<uint8_t>& b) {
        std::vector<uint8_t> extra;
        const bool bigSize = r.size >= kMax32, bigPacked = r.packed >= kMax32, bigOffset = r.offset >= kMax32;
        const bool wide = bigSize || bigPacked || bigOffset;
        if (wide) {
            put16(extra, 0x0001);
            put16(extra, 8u * (uint32_t{bigSize} + uint32_t{bigPacked} + uint32_t{bigOffset}));
            if (bigSize) put64(extra, r.size);
            if (bigPacked) put64(extra, r.packed);
            if (bigOffset) put64(extra, r.offset);
        }
        stampExtra(r, extra);
        put32(b, 0x02014B50u);
        put16(b, (3 << 8) | (wide ? 45 : 20));  // made on Unix: the mode below is one
        put16(b, wide ? 45 : 20);
        put16(b, flagsOf(r));
        put16(b, r.method);
        put16(b, r.time);
        put16(b, r.date);
        put32(b, r.crc);
        put32(b, bigPacked ? kMax32 : static_cast<uint32_t>(r.packed));
        put32(b, bigSize ? kMax32 : static_cast<uint32_t>(r.size));
        put16(b, static_cast<uint32_t>(r.name.size()));
        put16(b, static_cast<uint32_t>(extra.size()));
        put16(b, static_cast<uint32_t>(r.comment.size()));
        put16(b, 0);
        put16(b, 0);
        const uint32_t kind = r.directory ? 0040000u : 0100000u;
        put32(b, ((kind | (r.mode & 07777u)) << 16) | (r.directory ? 0x10u : 0u));
        put32(b, bigOffset ? kMax32 : static_cast<uint32_t>(r.offset));
        putText(b, r.name);
        b.insert(b.end(), extra.begin(), extra.end());
        putText(b, r.comment);
    }

    bool pump(int flush, std::string& err) {
        for (;;) {
            strm_.next_out = buf_.data();
            strm_.avail_out = static_cast<unsigned int>(buf_.size());
            const int rc = mz_deflate(&strm_, flush);
            const size_t got = buf_.size() - strm_.avail_out;
            packed_ += got;
            if (got && !sink_->write(buf_.data(), got)) return fail(err, "cannot write the archive");
            if (rc == MZ_STREAM_END) return true;
            if (rc != MZ_OK && rc != MZ_BUF_ERROR) return fail(err, "deflate failed");
            if (flush == MZ_NO_FLUSH && strm_.avail_in == 0 && strm_.avail_out > 0) return true;
        }
    }

    std::unique_ptr<ByteSink> sink_;
    std::vector<uint8_t> buf_;
    std::vector<Record> records_;
    std::unordered_set<std::string> names_;
    Record cur_;
    mz_stream strm_{};
    bool live_ = false;
    uint32_t crc_ = MZ_CRC32_INIT;
    uint64_t size_ = 0;
    uint64_t packed_ = 0;
};

}  // namespace

std::unique_ptr<Archive> openZip(std::unique_ptr<ByteSource> source, const ArchiveLimits& limits, std::string& err) {
    auto z = std::make_unique<ZipArchive>();
    if (!z->load(std::move(source), limits, err)) return nullptr;
    return z;
}

std::unique_ptr<ArchiveWriter> zipWriter(std::unique_ptr<ByteSink> sink) {
    return std::make_unique<ZipWriter>(std::move(sink));
}

}  // namespace bro::office
