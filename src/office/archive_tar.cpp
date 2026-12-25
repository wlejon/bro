// Tar: POSIX ustar with pax records and GNU long names read, ustar with pax
// records written, gzipped or not.

#include "office/archive.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <unordered_set>

namespace bro::office {

namespace {

constexpr size_t kBlock = 512;

uint64_t padded(uint64_t n) { return (n + kBlock - 1) / kBlock * kBlock; }

std::string field(const uint8_t* p, size_t n) {
    const void* z = std::memchr(p, 0, n);
    return std::string(reinterpret_cast<const char*>(p), z ? static_cast<const uint8_t*>(z) - p : n);
}

// A number in octal, or GNU's base 256 when the first bit is set.
bool number(const uint8_t* p, size_t n, uint64_t& out) {
    out = 0;
    if (p[0] & 0x80) {
        out = p[0] & 0x3F;
        for (size_t i = 1; i < n; ++i) {
            if (out >> 55) return false;
            out = (out << 8) | p[i];
        }
        return true;
    }
    size_t i = 0;
    while (i < n && p[i] == ' ') ++i;
    for (; i < n && p[i] >= '0' && p[i] <= '7'; ++i) {
        if (out >> 60) return false;
        out = (out << 3) | static_cast<uint64_t>(p[i] - '0');
    }
    return i == n || p[i] == 0 || p[i] == ' ';
}

uint32_t headerSum(const uint8_t* h) {
    uint32_t sum = 0;
    for (size_t i = 0; i < kBlock; ++i) sum += i >= 148 && i < 156 ? uint32_t{' '} : uint32_t{h[i]};
    return sum;
}

class TarStream final : public EntryStream {
public:
    TarStream(ByteSource& s, uint64_t at, uint64_t left) : source_(s), at_(at), left_(left) {}
    bool read(std::vector<uint8_t>& out, size_t want, std::string& err) override {
        const size_t n = static_cast<size_t>(std::min<uint64_t>(want, left_));
        const size_t base = out.size();
        out.resize(base + n);
        if (n && !source_.read(at_, out.data() + base, n)) {
            err = "the tar file is cut short";
            return false;
        }
        at_ += n;
        left_ -= n;
        return true;
    }

private:
    ByteSource& source_;
    uint64_t at_;
    uint64_t left_;
};

class TarArchive final : public Archive {
public:
    const char* format() const override { return "tar"; }

    bool load(std::unique_ptr<ByteSource> source, const ArchiveLimits& limits, std::string& err) {
        source_ = std::move(source);
        limits_ = limits;
        std::map<std::string, std::string> global, next;
        std::string longName, longLink;
        const uint64_t size = source_->size();
        uint64_t at = 0;
        uint8_t h[kBlock];
        while (at + kBlock <= size) {
            if (!source_->read(at, h, kBlock)) break;
            at += kBlock;
            if (std::all_of(h, h + kBlock, [](uint8_t b) { return b == 0; })) break;
            uint64_t sum = 0, n = 0, mtime = 0, mode = 0;
            err = entries_.empty() ? "this is not a tar file" : "the tar file is damaged";
            if (!number(h + 148, 8, sum) || sum != headerSum(h) || !number(h + 124, 12, n)) return false;
            if (!number(h + 136, 12, mtime)) mtime = 0;
            if (!number(h + 100, 8, mode)) mode = 0;
            const char type = static_cast<char>(h[156]);
            const bool meta = type == 'x' || type == 'g' || type == 'L' || type == 'K';
            if (meta) {
                std::string text;
                if (n > (1u << 20) || n > size - at) return false;
                text.resize(static_cast<size_t>(n));
                if (!source_->read(at, reinterpret_cast<uint8_t*>(text.data()), text.size())) return false;
                at += std::min(padded(n), size - at);
                if (type == 'L') longName = text.substr(0, text.find('\0'));
                else if (type == 'K') longLink = text.substr(0, text.find('\0'));
                else if (!paxRecords(text, type == 'g' ? global : next)) return false;
                continue;
            }
            for (const auto& [k, v] : global) next.emplace(k, v);
            ArchiveEntry e;
            e.name = field(h, 100);
            if (std::memcmp(h + 257, "ustar\0", 6) == 0)
                if (const std::string prefix = field(h + 345, 155); !prefix.empty()) e.name = prefix + "/" + e.name;
            e.linkTarget = field(h + 157, 100);
            e.mtimeMs = static_cast<int64_t>(mtime) * 1000;
            e.hasTime = true;
            e.mode = static_cast<uint32_t>(mode & 07777u);
            if (!longName.empty()) e.name = longName;
            if (!longLink.empty()) e.linkTarget = longLink;
            if (const auto it = next.find("path"); it != next.end()) e.name = it->second;
            if (const auto it = next.find("linkpath"); it != next.end()) e.linkTarget = it->second;
            if (const auto it = next.find("size"); it != next.end()) n = std::strtoull(it->second.c_str(), nullptr, 10);
            if (const auto it = next.find("mtime"); it != next.end())
                e.mtimeMs = static_cast<int64_t>(std::strtod(it->second.c_str(), nullptr) * 1000.0);
            next.clear();
            longName.clear();
            longLink.clear();
            if (!isUtf8(e.name)) e.name = cp437ToUtf8(e.name);
            while (e.name.starts_with("./")) e.name.erase(0, 2);
            e.directory = type == '5' || (!e.name.empty() && e.name.back() == '/');
            e.symlink = type == '1' || type == '2';
            const bool file = type == '0' || type == 0 || type == '7';
            const uint64_t held = e.symlink || type == '5' ? 0 : n;
            if (held > size - at) return false;
            e.offset = at;
            e.size = e.compressedSize = file ? held : 0;
            at += std::min(padded(held), size - at);
            // Devices and pipes are passed over, and so is the folder itself.
            if (e.name.empty() || e.name == "." || !(file || e.directory || e.symlink)) continue;
            if (e.directory && e.name.back() != '/') e.name += '/';
            if (entries_.size() >= limits_.maxEntries) {
                err = "the tar file has more than maxEntries entries";
                return false;
            }
            entries_.push_back(std::move(e));
        }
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
        if (err = refuseSize(e); !err.empty()) return nullptr;
        return std::make_unique<TarStream>(*source_, e.offset, e.size);
    }

private:
    // "<length> <key>=<value>\n", the length counting itself.
    static bool paxRecords(const std::string& text, std::map<std::string, std::string>& out) {
        size_t p = 0;
        while (p < text.size() && text[p] != 0) {
            const size_t space = text.find(' ', p);
            if (space == std::string::npos) return false;
            const uint64_t len = std::strtoull(text.c_str() + p, nullptr, 10);
            if (len < space - p + 3 || len > text.size() - p) return false;
            const std::string rec = text.substr(space + 1, static_cast<size_t>(len) - (space + 1 - p) - 1);
            const size_t eq = rec.find('=');
            if (eq == std::string::npos) return false;
            out[rec.substr(0, eq)] = rec.substr(eq + 1);
            p += static_cast<size_t>(len);
        }
        return true;
    }

    std::unique_ptr<ByteSource> source_;
};

// ---- the writer --------------------------------------------------------------

class TarWriter final : public ArchiveWriter {
public:
    TarWriter(std::unique_ptr<ByteSink> sink, bool gzip, int level)
        : sink_(std::move(sink)), gzip_(gzip), level_(level) {}

    bool begin(const NewEntry& entry, std::string& err) override {
        if (open_) return fail(err, "the last entry has not ended");
        cur_ = entry;
        std::replace(cur_.name.begin(), cur_.name.end(), '\\', '/');
        if (cur_.directory && !cur_.name.empty() && cur_.name.back() != '/') cur_.name += '/';
        if (const std::string why = unsafeEntryName(cur_.name); !why.empty())
            return fail(err, "'" + entry.name + "' is not a name for an entry: " + why);
        if (!names_.insert(cur_.name).second) return fail(err, "there is already an entry '" + cur_.name + "'");
        cur_.directory = cur_.name.back() == '/';
        data_.clear();
        open_ = true;
        return true;
    }

    bool write(const uint8_t* data, size_t n, std::string& err) override {
        if (!open_) return fail(err, "no entry is open");
        if (n && cur_.directory) return fail(err, "a folder holds no data");
        data_.insert(data_.end(), data, data + n);
        return true;
    }

    bool end(std::string& err) override {
        if (!open_) return fail(err, "no entry is open");
        open_ = false;
        const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                                std::chrono::system_clock::now().time_since_epoch())
                                .count();
        const int64_t mtime = std::max<int64_t>(cur_.hasTime ? cur_.mtimeMs / 1000 : now, 0);
        const uint32_t mode = cur_.mode ? cur_.mode : cur_.directory ? 0755u : 0644u;
        std::string pax;
        std::string name = cur_.name, prefix;
        const bool ascii = std::all_of(name.begin(), name.end(), [](char c) { return static_cast<uint8_t>(c) < 0x80; });
        if (!ascii || !split(name, prefix)) {
            addPax(pax, "path", cur_.name);
            prefix.clear();
            name = cur_.name.substr(0, 100);
            if (!ascii) std::replace_if(name.begin(), name.end(), [](char c) { return static_cast<uint8_t>(c) >= 0x80; }, '_');
        }
        const uint64_t size = data_.size();
        if (size >= (uint64_t{1} << 33)) addPax(pax, "size", std::to_string(size));
        std::vector<uint8_t> b;
        if (!pax.empty()) {
            header(b, "PaxHeader", "", 0644, pax.size(), mtime, 'x');
            b.insert(b.end(), pax.begin(), pax.end());
            b.resize(static_cast<size_t>(padded(b.size())));
        }
        header(b, name, prefix, mode, size, mtime, cur_.directory ? '5' : '0');
        const std::vector<uint8_t> zeros(static_cast<size_t>(padded(size) - size));
        const bool ok = emit(b.data(), b.size()) && emit(data_.data(), data_.size()) && emit(zeros.data(), zeros.size());
        data_.clear();
        return ok || fail(err, "cannot write the archive");
    }

    bool finish(const std::string&, std::string& err) override {
        if (open_ && !end(err)) return false;
        const std::vector<uint8_t> zeros(2 * kBlock);
        if (!emit(zeros.data(), zeros.size())) return fail(err, "cannot write the archive");
        if (gzip_) {
            const std::vector<uint8_t> packed = gzipBytes(all_.data(), all_.size(), level_);
            if (packed.empty() || !sink_->write(packed.data(), packed.size()))
                return fail(err, "cannot write the archive");
        }
        return sink_->close() || fail(err, "cannot write the archive");
    }

    ByteSink& sink() override { return *sink_; }

private:
    static bool fail(std::string& err, std::string why) {
        err = std::move(why);
        return false;
    }
    static void addPax(std::string& out, const std::string& key, const std::string& value) {
        const size_t rest = key.size() + value.size() + 3;  // the space, the '=' and the newline
        size_t len = rest;
        while (rest + std::to_string(len).size() != len) len = rest + std::to_string(len).size();
        out += std::to_string(len) + " " + key + "=" + value + "\n";
    }
    // Fits a name in ustar's 100 bytes and 155 more for the folders before it.
    static bool split(std::string& name, std::string& prefix) {
        if (name.size() <= 100) return true;
        for (size_t i = name.size() - 1; i-- > 0;) {
            if (name[i] != '/' || i > 155 || name.size() - i - 1 > 100) continue;
            prefix = name.substr(0, i);
            name.erase(0, i + 1);
            return true;
        }
        return false;
    }
    static void header(std::vector<uint8_t>& b, const std::string& name, const std::string& prefix, uint32_t mode,
                       uint64_t size, int64_t mtime, char type) {
        char h[kBlock] = {};
        std::memcpy(h, name.data(), std::min<size_t>(name.size(), 100));
        std::snprintf(h + 100, 8, "%07o", static_cast<unsigned>(mode & 07777u));
        std::snprintf(h + 108, 8, "%07o", 0u);
        std::snprintf(h + 116, 8, "%07o", 0u);
        const uint64_t shown = size < (uint64_t{1} << 33) ? size : 0;  // the pax record has it
        std::snprintf(h + 124, 12, "%011llo", static_cast<unsigned long long>(shown));
        std::snprintf(h + 136, 12, "%011llo", static_cast<unsigned long long>(mtime & 0x1FFFFFFFFLL));
        h[156] = type;
        std::memcpy(h + 257, "ustar\0" "00", 8);
        std::memcpy(h + 345, prefix.data(), std::min<size_t>(prefix.size(), 155));
        std::snprintf(h + 148, 8, "%06o", static_cast<unsigned>(headerSum(reinterpret_cast<const uint8_t*>(h))));
        h[155] = ' ';
        b.insert(b.end(), reinterpret_cast<const uint8_t*>(h), reinterpret_cast<const uint8_t*>(h) + kBlock);
    }
    bool emit(const uint8_t* data, size_t n) {
        if (n == 0) return true;
        if (!gzip_) return sink_->write(data, n);
        all_.insert(all_.end(), data, data + n);
        return true;
    }

    std::unique_ptr<ByteSink> sink_;
    bool gzip_;
    int level_;
    NewEntry cur_;
    std::vector<uint8_t> data_;
    std::vector<uint8_t> all_;
    std::unordered_set<std::string> names_;
};

}  // namespace

std::unique_ptr<Archive> openTar(std::unique_ptr<ByteSource> source, const ArchiveLimits& limits, std::string& err) {
    auto t = std::make_unique<TarArchive>();
    if (!t->load(std::move(source), limits, err)) return nullptr;
    return t;
}

std::unique_ptr<ArchiveWriter> tarWriter(std::unique_ptr<ByteSink> sink, bool gzip, int level) {
    return std::make_unique<TarWriter>(std::move(sink), gzip, level);
}

}  // namespace bro::office
