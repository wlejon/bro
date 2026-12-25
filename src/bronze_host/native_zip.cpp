// `bro.zip` (docs/zip-api.js): zip and tar archives read and written
// (src/office/archive.h), and gzip.

#include "bronze_host/native_office.h"
#include "bronze_host/host_access.h"
#include "office/archive.h"
#include "util/asset_path.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <system_error>

namespace bro::bronze_host {

namespace fs = std::filesystem;
using namespace bro::office;

// ---- shared helpers (native_office.h) ------------------------------------------

bool officeBytes(Value v, std::vector<uint8_t>& out) {
    if (ev::isString(v)) {
        const std::string s = ev::toUtf8(v);
        out.assign(s.begin(), s.end());
        return true;
    }
    if (auto ta = ev::typedArrayInfo(v)) {
        out.assign(ta.data, ta.data + ta.byteLength);
        return true;
    }
    if (ev::isTypedArray(v)) {
        out.clear();
        return true;
    }
    if (auto ab = ev::arrayBufferInfo(v)) {
        out.assign(ab.data, ab.data + ab.byteLength);
        return true;
    }
    if (ev::isArrayBuffer(v)) {
        out.clear();
        return true;
    }
    return false;
}

Value officeUint8(const uint8_t* data, size_t n) {
    if (n > ev::kMaxArrayBufferBytes) return ev::throwRangeError("the result is too long for one Uint8Array");
    Value arr = ev::createTypedArray(ev::elements::Uint8, static_cast<uint32_t>(n));
    if (n) ev::fillTypedArray(arr, std::span<const uint8_t>(data, n));
    return arr;
}

std::string officeReadPath(Value v, const char* what) {
    if (!ev::isString(v)) ev::throwTypeError(std::string(what) + ": a path is needed");
    return readableAssetPath(ev::toUtf8(v));
}

std::string officeWritePath(Value v, const char* what) {
    if (!ev::isString(v)) ev::throwTypeError(std::string(what) + ": a path is needed");
    std::string path = util::resolveAssetWritePath(ev::toUtf8(v));
    requirePathAccess(path, true);
    return path;
}

bool officeDateMs(Value v, double& ms) {
    if (ev::isNumber(v)) {
        ms = ev::toDouble(v);
    } else if (ev::isObject(v)) {
        const Value fn = ev::getProperty(v, "getTime");
        if (!ev::isFunction(fn)) return false;
        const ev::CallResult r = ev::call(fn, v, {});
        if (r.thrown || !ev::isNumber(r.value)) return false;
        ms = ev::toDouble(r.value);
    } else {
        return false;
    }
    return std::isfinite(ms) && std::fabs(ms) <= 8.64e15;
}

Value officeDate(double ms) {
    const Value arg = ev::fromDouble(ms);
    const ev::CallResult r = ev::construct(ev::globalValue("Date").value, std::span<const Value>(&arg, 1));
    return r.thrown ? ev::undefined() : r.value;
}

std::vector<std::string> officeKeys(Value v) {
    std::vector<std::string> out;
    const Value keys = ev::getProperty(ev::globalValue("Object").value, "keys");
    const ev::CallResult r = ev::call(keys, ev::undefined(), std::span<const Value>(&v, 1));
    if (r.thrown) return out;
    const double n = ev::toDouble(ev::getProperty(r.value, "length"));
    for (uint32_t i = 0; i < static_cast<uint32_t>(n); ++i) out.push_back(ev::toUtf8(ev::getElement(r.value, i)));
    return out;
}

namespace {

HostClass g_archiveClass;
HostClass g_readerClass;
HostClass g_writerClass;

struct HostArchive {
    std::shared_ptr<Archive> archive;
};
struct HostReader {
    std::shared_ptr<Archive> archive;  // the stream reads from it
    std::unique_ptr<EntryStream> stream;
};
struct HostWriter {
    std::unique_ptr<ArchiveWriter> writer;
    bool toFile = false;
};

[[noreturn]] void failWith(const char* what, const std::string& err) {
    ev::throwError(std::string(what) + ": " + err);
}

void limitArg(Value opts, const char* key, uint64_t& out) {
    const Value v = ev::getProperty(opts, key);
    if (ev::isUndefined(v)) return;
    const double d = ev::isNumber(v) ? ev::toDouble(v) : -1;
    if (!(d >= 0)) ev::throwTypeError(std::string("bro.zip: ") + key + " is a number of 0 or more");
    out = d >= 9e18 ? UINT64_MAX : static_cast<uint64_t>(d);
}

ArchiveLimits limitsArg(Value opts) {
    ArchiveLimits l;
    if (!ev::isObject(opts)) return l;
    limitArg(opts, "maxEntries", l.maxEntries);
    limitArg(opts, "maxEntryBytes", l.maxEntryBytes);
    limitArg(opts, "maxTotalBytes", l.maxTotalBytes);
    if (const Value r = ev::getProperty(opts, "maxRatio"); ev::isNumber(r)) l.maxRatio = ev::toDouble(r);
    return l;
}

std::shared_ptr<Archive> openFrom(Value src, Value opts, const char* what) {
    std::string err;
    std::unique_ptr<ByteSource> source;
    if (ev::isString(src)) {
        source = fileSource(officeReadPath(src, what), err);
        if (!source) failWith(what, err);
    } else {
        std::vector<uint8_t> bytes;
        if (!officeBytes(src, bytes)) ev::throwTypeError(std::string(what) + ": a path or bytes are needed");
        source = memorySource(std::move(bytes));
    }
    std::shared_ptr<Archive> a = openArchive(std::move(source), limitsArg(opts), err);
    if (!a) failWith(what, err);
    return a;
}

Archive& archiveOf(Value self) {
    auto* h = static_cast<HostArchive*>(g_archiveClass.unwrap(self));
    if (!h || !h->archive) ev::throwTypeError("the archive is closed");
    return *h->archive;
}

size_t entryArg(Archive& a, Value v, const char* what) {
    if (ev::isNumber(v)) {
        const double d = ev::toDouble(v);
        if (d >= 0 && d < static_cast<double>(a.entries().size())) return static_cast<size_t>(d);
        ev::throwRangeError(std::string(what) + ": no entry " + ev::toUtf8(v));
    }
    if (!ev::isString(v)) ev::throwTypeError(std::string(what) + ": an entry's name is needed");
    const std::string name = ev::toUtf8(v);
    const int64_t i = a.find(name);
    if (i < 0) ev::throwError(std::string(what) + ": there is no entry '" + name + "'");
    return static_cast<size_t>(i);
}

std::vector<uint8_t> readEntry(Archive& a, size_t i, const char* what) {
    std::vector<uint8_t> out;
    std::string err;
    if (!a.readAll(i, out, err)) failWith(what, err);
    return out;
}

Value entryValue(const ArchiveEntry& e) {
    ObjectBuilder b;
    b.set("name", e.name);
    b.set("size", e.size);
    b.set("compressedSize", e.compressedSize);
    b.set("directory", e.directory);
    b.set("date", e.hasTime ? officeDate(static_cast<double>(e.mtimeMs)) : ev::null());
    if (e.method == 0) b.set("method", "stored");
    else if (e.method == 8) b.set("method", "deflate");
    else b.set("method", static_cast<uint32_t>(e.method));
    b.set("crc32", e.crc);
    b.set("mode", e.mode);
    b.set("encrypted", e.encrypted);
    b.set("link", e.symlink);
    b.set("linkTarget", e.linkTarget);
    b.set("comment", e.comment);
    return b.get();
}

std::string textOf(const std::vector<uint8_t>& b) {
    const size_t skip = b.size() >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF ? 3 : 0;
    return std::string(b.begin() + static_cast<std::ptrdiff_t>(skip), b.end());
}

void decorateArchive(ObjectBuilder& p) {
    p.accessor("format", [](Value self, std::span<const Value>) -> Value {
        return ev::fromUtf8(archiveOf(self).format());
    });
    p.accessor("comment", [](Value self, std::span<const Value>) -> Value {
        return ev::fromUtf8(archiveOf(self).comment());
    });
    p.accessor("length", [](Value self, std::span<const Value>) -> Value {
        return ev::fromDouble(static_cast<double>(archiveOf(self).entries().size()));
    });
    p.def("list", 0, [](Value self, std::span<const Value>) -> Value {
        const auto& es = archiveOf(self).entries();
        return hostArrayOf(es.size(), [&](size_t i) { return entryValue(es[i]); });
    });
    p.def("names", 0, [](Value self, std::span<const Value>) -> Value {
        const auto& es = archiveOf(self).entries();
        return hostArrayOf(es.size(), [&](size_t i) { return ev::fromUtf8(es[i].name); });
    });
    p.def("has", 1, [](Value self, std::span<const Value> a) -> Value {
        const Value n = argAt(a, 0);
        return ev::fromBool(ev::isString(n) && archiveOf(self).find(ev::toUtf8(n)) >= 0);
    });
    p.def("entry", 1, [](Value self, std::span<const Value> a) -> Value {
        Archive& z = archiveOf(self);
        const int64_t i = ev::isString(argAt(a, 0)) ? z.find(ev::toUtf8(a[0])) : -1;
        return i < 0 ? ev::null() : entryValue(z.entries()[static_cast<size_t>(i)]);
    });
    p.def("read", 1, [](Value self, std::span<const Value> a) -> Value {
        Archive& z = archiveOf(self);
        return officeUint8(readEntry(z, entryArg(z, argAt(a, 0), "ZipArchive.read"), "ZipArchive.read"));
    });
    p.def("text", 1, [](Value self, std::span<const Value> a) -> Value {
        Archive& z = archiveOf(self);
        return ev::fromUtf8(textOf(readEntry(z, entryArg(z, argAt(a, 0), "ZipArchive.text"), "ZipArchive.text")));
    });
    p.def("reader", 1, [](Value self, std::span<const Value> a) -> Value {
        Archive& z = archiveOf(self);
        const size_t i = entryArg(z, argAt(a, 0), "ZipArchive.reader");
        auto r = std::make_unique<HostReader>();
        r->archive = static_cast<HostArchive*>(g_archiveClass.unwrap(self))->archive;
        std::string err;
        r->stream = z.open(i, err);
        if (!r->stream) failWith("ZipArchive.reader", err);
        return g_readerClass.createInstance(std::move(r));
    });
    p.def("extract", 2, [](Value self, std::span<const Value> a) -> Value {
        Archive& z = archiveOf(self);
        const std::string dir = officeWritePath(argAt(a, 0), "ZipArchive.extract");
        const Value opts = argAt(a, 1);
        ExtractOptions o;
        if (ev::isObject(opts)) {
            o.overwrite = ev::toBool(ev::getProperty(opts, "overwrite"));
            const Value filter = ev::getProperty(opts, "filter");
            if (ev::isFunction(filter)) {
                o.all = false;
                for (size_t i = 0; i < z.entries().size(); ++i) {
                    const Value e = entryValue(z.entries()[i]);
                    const ev::CallResult r = ev::call(filter, ev::undefined(), std::span<const Value>(&e, 1));
                    if (r.thrown) ev::throwValue(r.value);
                    if (ev::toBool(r.value)) o.only.push_back(i);
                }
            } else if (ev::isArray(filter)) {
                o.all = false;
                const auto n = static_cast<uint32_t>(ev::toDouble(ev::getProperty(filter, "length")));
                for (uint32_t i = 0; i < n; ++i)
                    o.only.push_back(entryArg(z, ev::getElement(filter, i), "ZipArchive.extract"));
            } else if (!ev::isUndefined(filter)) {
                return ev::throwTypeError("ZipArchive.extract: filter is a function of an entry, or a list of names");
            }
        }
        ExtractResult result;
        std::string err;
        if (!extractArchive(z, dir, o, result, err)) failWith("ZipArchive.extract", err);
        ObjectBuilder out;
        out.set("files", result.files);
        out.set("directories", result.directories);
        out.set("bytes", result.bytes);
        return out.get();
    });
    p.def("close", 0, [](Value self, std::span<const Value>) -> Value {
        if (auto* h = static_cast<HostArchive*>(g_archiveClass.unwrap(self))) h->archive.reset();
        return ev::undefined();
    });
}

void decorateReader(ObjectBuilder& p) {
    p.def("read", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* r = static_cast<HostReader*>(g_readerClass.unwrap(self));
        if (!r || !r->stream) return ev::null();
        const double want = hasArg(a, 0) ? numAt(a, 0) : 65536.0;
        if (!(want >= 1)) return ev::throwRangeError("ZipEntryReader.read: a number of bytes of 1 or more");
        std::vector<uint8_t> out;
        std::string err;
        const auto most = static_cast<size_t>(std::min(want, static_cast<double>(ev::kMaxArrayBufferBytes)));
        if (!r->stream->read(out, most, err)) failWith("ZipEntryReader.read", err);
        if (out.empty()) {
            r->stream.reset();
            return ev::null();
        }
        return officeUint8(out);
    });
}

// ---- writing ---------------------------------------------------------------------

ArchiveWriter& writerOf(Value self) {
    auto* h = static_cast<HostWriter*>(g_writerClass.unwrap(self));
    if (!h || !h->writer) ev::throwTypeError("the archive is finished");
    return *h->writer;
}

NewEntry newEntry(const std::string& name, Value opts, const char* what) {
    NewEntry e;
    e.name = name;
    if (!ev::isObject(opts)) return e;
    if (const Value d = ev::getProperty(opts, "date"); !ev::isUndefined(d) && !ev::isNull(d)) {
        double ms = 0;
        if (!officeDateMs(d, ms)) ev::throwTypeError(std::string(what) + ": date is a Date");
        e.mtimeMs = static_cast<int64_t>(ms);
        e.hasTime = true;
    }
    if (const Value l = ev::getProperty(opts, "level"); ev::isNumber(l))
        e.level = static_cast<int>(std::clamp(ev::toDouble(l), 0.0, 9.0));
    if (ev::toBool(ev::getProperty(opts, "store"))) e.level = 0;
    if (const Value m = ev::getProperty(opts, "mode"); ev::isNumber(m))
        e.mode = static_cast<uint32_t>(std::clamp(ev::toDouble(m), 0.0, 4095.0));
    if (const Value c = ev::getProperty(opts, "comment"); ev::isString(c)) e.comment = ev::toUtf8(c);
    return e;
}

std::string nameArg(Value v, const char* what) {
    if (!ev::isString(v)) ev::throwTypeError(std::string(what) + ": an entry's name is needed");
    return ev::toUtf8(v);
}

void addBytes(ArchiveWriter& w, NewEntry e, const std::vector<uint8_t>& data, const char* what) {
    e.sizeKnown = true;
    e.size = data.size();
    std::string err;
    if (!w.begin(e, err) || !w.write(data.data(), data.size(), err) || !w.end(err)) failWith(what, err);
}

void addPath(ArchiveWriter& w, NewEntry e, const fs::path& path, const char* what) {
    const std::u8string u = path.u8string();
    std::string err;
    auto source = fileSource(std::string(u.begin(), u.end()), err);
    if (!source) failWith(what, err);
    std::error_code ec;
    if (!e.hasTime) {
        const auto written = fs::last_write_time(path, ec);
        if (!ec) {
            const auto age = fs::file_time_type::clock::now() - written;
            const auto when = std::chrono::system_clock::now().time_since_epoch() - age;
            e.mtimeMs = std::chrono::duration_cast<std::chrono::milliseconds>(when).count();
            e.hasTime = true;
        }
    }
#ifndef _WIN32
    if (!e.mode) e.mode = static_cast<uint32_t>(fs::status(path, ec).permissions()) & 0777u;
#endif
    e.sizeKnown = true;
    e.size = source->size();
    if (!w.begin(e, err)) failWith(what, err);
    std::vector<uint8_t> buf(1 << 20);
    for (uint64_t at = 0; at < e.size;) {
        const size_t n = static_cast<size_t>(std::min<uint64_t>(buf.size(), e.size - at));
        if (!source->read(at, buf.data(), n)) failWith(what, "'" + e.name + "' changed while it was read");
        if (!w.write(buf.data(), n, err)) failWith(what, err);
        at += n;
    }
    if (!w.end(err)) failWith(what, err);
}

std::string utf8Path(const fs::path& p) {
    const std::u8string u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}

Value writerAddFolder(Value self, std::span<const Value> a) {
    ArchiveWriter& w = writerOf(self);
    const std::string dir = officeReadPath(argAt(a, 0), "ZipWriter.addFolder");
    const Value opts = argAt(a, 1);
    std::string prefix;
    Value filter = ev::undefined();
    if (ev::isObject(opts)) {
        if (const Value p = ev::getProperty(opts, "prefix"); ev::isString(p)) prefix = ev::toUtf8(p);
        filter = ev::getProperty(opts, "filter");
    }
    if (!prefix.empty() && prefix.back() != '/') prefix += '/';
    const fs::path root(std::u8string(dir.begin(), dir.end()));
    std::error_code ec;
    if (!fs::is_directory(root, ec)) failWith("ZipWriter.addFolder", "'" + dir + "' is not a folder");
    // By name, so the same folder gives the same archive; links are left out.
    std::vector<std::pair<std::string, bool>> found;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        const fs::file_status st = it->symlink_status(ec);
        if (fs::is_directory(st) || fs::is_regular_file(st))
            found.emplace_back(utf8Path(it->path().lexically_relative(root)), fs::is_directory(st));
    }
    if (ec) failWith("ZipWriter.addFolder", "'" + dir + "' cannot be read: " + ec.message());
    std::sort(found.begin(), found.end());
    double files = 0;
    for (const auto& [name, folder] : found) {
        const std::string entry = prefix + name + (folder ? "/" : "");
        if (ev::isFunction(filter)) {
            const Value n = ev::fromUtf8(entry);
            const ev::CallResult r = ev::call(filter, ev::undefined(), std::span<const Value>(&n, 1));
            if (r.thrown) ev::throwValue(r.value);
            if (!ev::toBool(r.value)) continue;
        }
        NewEntry e = newEntry(entry, opts, "ZipWriter.addFolder");
        e.comment.clear();
        if (folder) {
            e.directory = true;
            addBytes(w, e, {}, "ZipWriter.addFolder");
        } else {
            addPath(w, e, root / fs::path(std::u8string(name.begin(), name.end())), "ZipWriter.addFolder");
            ++files;
        }
    }
    return ev::fromDouble(files);
}

void decorateWriter(ObjectBuilder& p) {
    p.def("add", 3, [](Value self, std::span<const Value> a) -> Value {
        ArchiveWriter& w = writerOf(self);
        const std::string name = nameArg(argAt(a, 0), "ZipWriter.add");
        std::vector<uint8_t> data;
        if (!officeBytes(argAt(a, 1), data)) return ev::throwTypeError("ZipWriter.add: data is a string or bytes");
        addBytes(w, newEntry(name, argAt(a, 2), "ZipWriter.add"), data, "ZipWriter.add");
        return self;
    });
    p.def("addFile", 3, [](Value self, std::span<const Value> a) -> Value {
        ArchiveWriter& w = writerOf(self);
        const std::string name = nameArg(argAt(a, 0), "ZipWriter.addFile");
        const std::string path = officeReadPath(argAt(a, 1), "ZipWriter.addFile");
        addPath(w, newEntry(name, argAt(a, 2), "ZipWriter.addFile"), fs::path(std::u8string(path.begin(), path.end())),
                "ZipWriter.addFile");
        return self;
    });
    p.def("addFolder", 2, writerAddFolder);
    p.def("folder", 2, [](Value self, std::span<const Value> a) -> Value {
        ArchiveWriter& w = writerOf(self);
        NewEntry e = newEntry(nameArg(argAt(a, 0), "ZipWriter.folder"), argAt(a, 1), "ZipWriter.folder");
        e.directory = true;
        addBytes(w, e, {}, "ZipWriter.folder");
        return self;
    });
    p.def("begin", 2, [](Value self, std::span<const Value> a) -> Value {
        ArchiveWriter& w = writerOf(self);
        std::string err;
        if (!w.begin(newEntry(nameArg(argAt(a, 0), "ZipWriter.begin"), argAt(a, 1), "ZipWriter.begin"), err))
            failWith("ZipWriter.begin", err);
        return self;
    });
    p.def("write", 1, [](Value self, std::span<const Value> a) -> Value {
        ArchiveWriter& w = writerOf(self);
        std::vector<uint8_t> data;
        std::string err;
        if (!officeBytes(argAt(a, 0), data)) return ev::throwTypeError("ZipWriter.write: data is a string or bytes");
        if (!w.write(data.data(), data.size(), err)) failWith("ZipWriter.write", err);
        return self;
    });
    p.def("end", 0, [](Value self, std::span<const Value>) -> Value {
        std::string err;
        if (!writerOf(self).end(err)) failWith("ZipWriter.end", err);
        return self;
    });
    p.def("take", 0, [](Value self, std::span<const Value>) -> Value {
        ArchiveWriter& w = writerOf(self);
        // An open entry's header is still to be completed.
        if (w.entryOpen()) return ev::throwError("ZipWriter.take: end the entry first");
        return officeUint8(w.sink().take());
    });
    p.def("finish", 1, [](Value self, std::span<const Value> a) -> Value {
        ArchiveWriter& w = writerOf(self);
        std::string comment, err;
        if (const Value o = argAt(a, 0); ev::isObject(o))
            if (const Value c = ev::getProperty(o, "comment"); ev::isString(c)) comment = ev::toUtf8(c);
        if (!w.finish(comment, err)) failWith("ZipWriter.finish", err);
        auto* h = static_cast<HostWriter*>(g_writerClass.unwrap(self));
        const double written = static_cast<double>(w.sink().tell());
        const std::vector<uint8_t> bytes = w.sink().take();
        h->writer.reset();
        return h->toFile ? ev::fromDouble(written) : officeUint8(bytes);
    });
}

std::unique_ptr<ArchiveWriter> makeWriter(std::unique_ptr<ByteSink> sink, const std::string& format, int level) {
    if (format == "zip") return zipWriter(std::move(sink));
    if (format == "tar") return tarWriter(std::move(sink), false, level);
    if (format == "tar.gz") return tarWriter(std::move(sink), true, level);
    ev::throwTypeError("bro.zip: format is 'zip', 'tar' or 'tar.gz'");
}

std::string formatOf(const std::string& path) {
    std::string low = path;
    std::transform(low.begin(), low.end(), low.begin(),
                   [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
    if (low.ends_with(".tar.gz") || low.ends_with(".tgz")) return "tar.gz";
    return low.ends_with(".tar") ? "tar" : "zip";
}

Value zipCreate(Value, std::span<const Value> a) {
    const bool toFile = ev::isString(argAt(a, 0));
    const Value opts = toFile ? argAt(a, 1) : argAt(a, 0);
    std::string format = toFile ? formatOf(ev::toUtf8(a[0])) : "zip";
    int level = 6;
    if (ev::isObject(opts)) {
        if (const Value f = ev::getProperty(opts, "format"); ev::isString(f)) format = ev::toUtf8(f);
        if (const Value l = ev::getProperty(opts, "level"); ev::isNumber(l))
            level = static_cast<int>(std::clamp(ev::toDouble(l), 0.0, 9.0));
    }
    if (format != "zip" && format != "tar" && format != "tar.gz")
        return ev::throwTypeError("bro.zip.create: format is 'zip', 'tar' or 'tar.gz'");
    std::string err;
    auto sink = toFile ? fileSink(officeWritePath(a[0], "bro.zip.create"), err) : memorySink();
    if (!sink) failWith("bro.zip.create", err);
    auto w = std::make_unique<HostWriter>();
    w->toFile = toFile;
    w->writer = makeWriter(std::move(sink), format, level);
    return g_writerClass.createInstance(std::move(w));
}

Value zipOpen(Value, std::span<const Value> a) {
    auto h = std::make_unique<HostArchive>();
    h->archive = openFrom(argAt(a, 0), argAt(a, 1), "bro.zip.open");
    return g_archiveClass.createInstance(std::move(h));
}

Value zipPack(Value, std::span<const Value> a) {
    const Value files = argAt(a, 0);
    const Value opts = argAt(a, 1);
    if (!ev::isObject(files)) return ev::throwTypeError("bro.zip.pack: an object of names and their contents is needed");
    std::string format = "zip";
    if (ev::isObject(opts))
        if (const Value f = ev::getProperty(opts, "format"); ev::isString(f)) format = ev::toUtf8(f);
    auto w = makeWriter(memorySink(), format, 6);
    for (const std::string& name : officeKeys(files)) {
        std::vector<uint8_t> data;
        if (!officeBytes(ev::getProperty(files, name), data))
            return ev::throwTypeError("bro.zip.pack: '" + name + "' is a string or bytes");
        addBytes(*w, newEntry(name, opts, "bro.zip.pack"), data, "bro.zip.pack");
    }
    std::string err;
    if (!w->finish({}, err)) failWith("bro.zip.pack", err);
    return officeUint8(w->sink().take());
}

Value zipUnpack(Value, std::span<const Value> a) {
    const auto z = openFrom(argAt(a, 0), argAt(a, 1), "bro.zip.unpack");
    ObjectBuilder out;
    uint64_t total = 0;
    for (size_t i = 0; i < z->entries().size(); ++i) {
        const ArchiveEntry& e = z->entries()[i];
        if (e.directory || e.symlink) continue;
        total += e.size;
        if (total > z->limits().maxTotalBytes) failWith("bro.zip.unpack", "it expands to more than maxTotalBytes");
        out.set(e.name, officeUint8(readEntry(*z, i, "bro.zip.unpack")));
    }
    return out.get();
}

Value zipGzip(Value, std::span<const Value> a) {
    std::vector<uint8_t> data;
    if (!officeBytes(argAt(a, 0), data)) return ev::throwTypeError("bro.zip.gzip: a string or bytes are needed");
    int level = 6;
    if (const Value o = argAt(a, 1); ev::isObject(o))
        if (const Value l = ev::getProperty(o, "level"); ev::isNumber(l))
            level = static_cast<int>(std::clamp(ev::toDouble(l), 0.0, 9.0));
    return officeUint8(gzipBytes(data.data(), data.size(), level));
}

Value zipGunzip(Value, std::span<const Value> a) {
    std::vector<uint8_t> data, out;
    if (!officeBytes(argAt(a, 0), data)) return ev::throwTypeError("bro.zip.gunzip: bytes are needed");
    uint64_t most = ev::kMaxArrayBufferBytes;
    if (const Value o = argAt(a, 1); ev::isObject(o)) limitArg(o, "maxBytes", most);
    std::string err;
    if (!gunzipBytes(data.data(), data.size(), most, out, err)) failWith("bro.zip.gunzip", err);
    return officeUint8(out);
}

ev::NativeFn illegal(const char* name, const char* use) {
    const std::string message = std::string(name) + ": use " + use;
    return [message](Value, std::span<const Value>) -> Value { return ev::throwTypeError(message); };
}

}  // namespace

void installZipApi(Value broRoot) {
    g_archiveClass.install("ZipArchive", 0, illegal("ZipArchive", "bro.zip.open"), decorateArchive, false);
    g_readerClass.install("ZipEntryReader", 0, illegal("ZipEntryReader", "ZipArchive.reader"), decorateReader, false);
    g_writerClass.install("ZipWriter", 0, illegal("ZipWriter", "bro.zip.create"), decorateWriter, false);
    ObjectBuilder zip;
    zip.def("open", 2, zipOpen);
    zip.def("create", 2, zipCreate);
    zip.def("pack", 2, zipPack);
    zip.def("unpack", 2, zipUnpack);
    zip.def("gzip", 2, zipGzip);
    zip.def("gunzip", 2, zipGunzip);
    ev::setProperty(broRoot, "zip", zip.get());
}

}  // namespace bro::bronze_host
