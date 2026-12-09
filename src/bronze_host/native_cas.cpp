// bro.cas — Content-addressed storage (BLAKE3, FastCDC, Merkle DAG manifests,
// mark-and-sweep GC, and resumable BRCA delta sync) over brocas.

#include "bronze_host/host_access.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_values.h"
#include "util/asset_path.h"

#include <brocas/cas.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace bro::bronze_host {

namespace {

HostClass g_casStoreClass;

struct HostCasStore {
    std::unique_ptr<bro::cas::Store> store;
};

HostCasStore* unwrapStore(Value v) {
    if (!ev::isObject(v)) return nullptr;
    return static_cast<HostCasStore*>(g_casStoreClass.unwrap(v));
}

// Copy bytes out of a TypedArray, ArrayBuffer, or UTF-8 string immediately so
// no pointer into Bronze's moving heap is held across any allocation.
bool extractBytes(Value v, std::vector<uint8_t>& out) {
    if (auto ta = ev::typedArrayInfo(v)) {
        out.assign(ta.data, ta.data + ta.byteLength);
        return true;
    }
    if (auto ab = ev::arrayBufferInfo(v)) {
        out.assign(ab.data, ab.data + ab.byteLength);
        return true;
    }
    if (ev::isString(v)) {
        const std::string s = ev::toUtf8(v);
        out.assign(reinterpret_cast<const uint8_t*>(s.data()),
                   reinterpret_cast<const uint8_t*>(s.data()) + s.size());
        return true;
    }
    return false;
}

Value makeUint8Copy(const std::vector<uint8_t>& bytes) {
    Value ta = ev::createTypedArray(ev::elements::Uint8, static_cast<uint32_t>(bytes.size()));
    if (!bytes.empty()) {
        if (auto info = ev::typedArrayInfo(ta)) {
            std::memcpy(info.data, bytes.data(), std::min<size_t>(info.byteLength, bytes.size()));
        }
    }
    return ta;
}

std::optional<bro::cas::Hash256> parseHashArg(Value v, const char* fnName) {
    if (!ev::isString(v)) {
        ev::throwTypeError(std::string(fnName) + ": 64-character hex hash required");
        return std::nullopt;
    }
    const std::string hex = ev::toUtf8(v);
    auto h = bro::cas::Hash256::from_hex(hex);
    if (!h) {
        ev::throwTypeError(std::string(fnName) + ": invalid BLAKE3 hex hash");
        return std::nullopt;
    }
    return h;
}

bro::cas::ChunkOptions parseChunkOptions(Value optsVal) {
    bro::cas::ChunkOptions opts;
    if (!ev::isObject(optsVal)) return opts;
    ev::Persistent o(optsVal);
    auto readU32 = [&](const char* key, uint32_t& dst) {
        Value v = ev::getProperty(o.get(), key);
        if (ev::isNumber(v)) {
            double d = ev::toDouble(v);
            if (std::isfinite(d) && d > 0) dst = static_cast<uint32_t>(d);
        }
    };
    readU32("minSize", opts.min_size);
    readU32("avgSize", opts.avg_size);
    readU32("maxSize", opts.max_size);
    readU32("normalization", opts.normalization);
    if (opts.min_size < 64) opts.min_size = 64;
    if (opts.avg_size < opts.min_size) opts.avg_size = opts.min_size * 2;
    if (opts.max_size < opts.avg_size) opts.max_size = opts.avg_size * 2;
    return opts;
}

std::string resolveStorePath(const std::string& raw, bool write) {
    if (raw.empty()) {
        ev::throwTypeError("bro.cas: non-empty path required");
        return {};
    }
    std::string resolved = write ? util::resolveAssetWritePath(raw) : util::resolveAssetPath(raw);
    requirePathAccess(resolved, write);
    return resolved;
}

Value js_cas_hash(Value, std::span<const Value> a) {
    if (a.empty()) return ev::throwTypeError("bro.cas.hash(bytesOrString): argument required");
    std::vector<uint8_t> bytes;
    if (!extractBytes(a[0], bytes)) {
        return ev::throwTypeError("bro.cas.hash: expected Uint8Array, ArrayBuffer, or string");
    }
    const auto h = bro::cas::Hasher::hash(bytes.data(), bytes.size());
    return ev::fromUtf8(h.to_hex());
}

Value js_cas_chunk(Value, std::span<const Value> a) {
    if (a.empty()) return ev::throwTypeError("bro.cas.chunk(bytesOrString, opts?): argument required");
    std::vector<uint8_t> bytes;
    if (!extractBytes(a[0], bytes)) {
        return ev::throwTypeError("bro.cas.chunk: expected Uint8Array, ArrayBuffer, or string");
    }
    const bro::cas::ChunkOptions opts = a.size() >= 2 ? parseChunkOptions(a[1]) : bro::cas::ChunkOptions{};
    const std::vector<bro::cas::ChunkInfo> chunks = bro::cas::chunk_buffer(bytes.data(), bytes.size(), opts);
    return hostArrayOf(chunks.size(), [&](size_t i) -> Value {
        ObjectBuilder item;
        item.set("hash", ev::fromUtf8(chunks[i].hash.to_hex()));
        item.set("offset", ev::fromDouble(static_cast<double>(chunks[i].offset)));
        item.set("size", ev::fromDouble(static_cast<double>(chunks[i].size)));
        return item.get();
    });
}

void decorateCasStore(ObjectBuilder& b) {
    b.accessor("rootDir",
        [](Value self, std::span<const Value>) -> Value {
            auto* h = unwrapStore(self);
            if (!h || !h->store) return ev::throwTypeError("CasStore.rootDir: invalid store");
            return ev::fromUtf8(h->store->root_dir().string());
        },
        nullptr);

    b.def("putChunk", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* h = unwrapStore(self);
        if (!h || !h->store) return ev::throwTypeError("CasStore.putChunk: invalid store");
        if (a.empty()) return ev::throwTypeError("CasStore.putChunk(bytesOrString): argument required");
        std::vector<uint8_t> bytes;
        if (!extractBytes(a[0], bytes)) {
            return ev::throwTypeError("CasStore.putChunk: expected Uint8Array, ArrayBuffer, or string");
        }
        const auto hash = h->store->put_chunk(bytes.data(), bytes.size());
        return ev::fromUtf8(hash.to_hex());
    });

    b.def("hasChunk", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* h = unwrapStore(self);
        if (!h || !h->store) return ev::throwTypeError("CasStore.hasChunk: invalid store");
        if (a.empty()) return ev::throwTypeError("CasStore.hasChunk(hash): hash required");
        auto hash = parseHashArg(a[0], "CasStore.hasChunk");
        if (!hash) return ev::undefined();
        return ev::fromBool(h->store->has_chunk(*hash));
    });

    b.def("chunkSize", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* h = unwrapStore(self);
        if (!h || !h->store) return ev::throwTypeError("CasStore.chunkSize: invalid store");
        if (a.empty()) return ev::throwTypeError("CasStore.chunkSize(hash): hash required");
        auto hash = parseHashArg(a[0], "CasStore.chunkSize");
        if (!hash) return ev::undefined();
        auto sz = h->store->chunk_size(*hash);
        return sz ? ev::fromDouble(static_cast<double>(*sz)) : ev::null();
    });

    b.def("readChunk", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* h = unwrapStore(self);
        if (!h || !h->store) return ev::throwTypeError("CasStore.readChunk: invalid store");
        if (a.empty()) return ev::throwTypeError("CasStore.readChunk(hash): hash required");
        auto hash = parseHashArg(a[0], "CasStore.readChunk");
        if (!hash) return ev::undefined();
        auto bytes = h->store->read_chunk(*hash);
        if (!bytes) return ev::null();
        return makeUint8Copy(*bytes);
    });

    b.def("listChunks", 0, [](Value self, std::span<const Value>) -> Value {
        auto* h = unwrapStore(self);
        if (!h || !h->store) return ev::throwTypeError("CasStore.listChunks: invalid store");
        const auto chunks = h->store->list_chunks();
        return hostArrayOf(chunks.size(), [&](size_t i) -> Value {
            return ev::fromUtf8(chunks[i].to_hex());
        });
    });

    b.def("ingestDir", 2, [](Value self, std::span<const Value> a) -> Value {
        auto* h = unwrapStore(self);
        if (!h || !h->store) return ev::throwTypeError("CasStore.ingestDir: invalid store");
        if (a.empty() || !ev::isString(a[0])) {
            return ev::throwTypeError("CasStore.ingestDir(dirPath, opts?): dirPath required");
        }
        const std::string resolved = resolveStorePath(ev::toUtf8(a[0]), /*write=*/false);
        bro::cas::IngestOptions opts;
        if (a.size() >= 2 && ev::isObject(a[1])) {
            ev::Persistent o(a[1]);
            Value ct = ev::getProperty(o.get(), "chunkThreshold");
            if (ev::isNumber(ct)) {
                double d = ev::toDouble(ct);
                if (std::isfinite(d) && d >= 64) opts.chunk_threshold = static_cast<uint32_t>(d);
            }
            opts.chunk_options = parseChunkOptions(o.get());
        }
        try {
            const auto root = bro::cas::ingest_directory(*h->store, resolved, opts);
            return ev::fromUtf8(root.to_hex());
        } catch (const std::exception& e) {
            return ev::throwError(e.what());
        }
    });

    b.def("checkoutDir", 3, [](Value self, std::span<const Value> a) -> Value {
        auto* h = unwrapStore(self);
        if (!h || !h->store) return ev::throwTypeError("CasStore.checkoutDir: invalid store");
        if (a.size() < 2 || !ev::isString(a[1])) {
            return ev::throwTypeError("CasStore.checkoutDir(rootHash, targetDir, opts?): arguments required");
        }
        auto rootHash = parseHashArg(a[0], "CasStore.checkoutDir");
        if (!rootHash) return ev::undefined();
        const std::string resolved = resolveStorePath(ev::toUtf8(a[1]), /*write=*/true);

        bro::cas::CheckoutOptions opts;
        if (a.size() >= 3 && ev::isObject(a[2])) {
            ev::Persistent o(a[2]);
            Value rp = ev::getProperty(o.get(), "restorePermissions");
            if (ev::isBool(rp)) opts.restore_permissions = ev::toBool(rp);
            Value rm = ev::getProperty(o.get(), "restoreMtime");
            if (ev::isBool(rm)) opts.restore_mtime = ev::toBool(rm);
            Value rs = ev::getProperty(o.get(), "restoreSymlinks");
            if (ev::isBool(rs)) opts.restore_symlinks = ev::toBool(rs);
        }

        const auto stats = bro::cas::checkout_directory(*h->store, *rootHash, resolved, opts);
        ObjectBuilder out;
        out.set("ok", ev::fromBool(stats.ok));
        out.set("filesCreated", ev::fromDouble(static_cast<double>(stats.files_created)));
        out.set("dirsCreated", ev::fromDouble(static_cast<double>(stats.dirs_created)));
        out.set("symlinksCreated", ev::fromDouble(static_cast<double>(stats.symlinks_created)));
        out.set("totalBytes", ev::fromDouble(static_cast<double>(stats.total_bytes)));
        return out.get();
    });

    b.def("inspectManifest", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* h = unwrapStore(self);
        if (!h || !h->store) return ev::throwTypeError("CasStore.inspectManifest: invalid store");
        if (a.empty()) return ev::throwTypeError("CasStore.inspectManifest(rootHash): hash required");
        auto hash = parseHashArg(a[0], "CasStore.inspectManifest");
        if (!hash) return ev::undefined();

        auto raw = h->store->read_chunk(*hash);
        if (!raw) return ev::null();

        const auto reachable = bro::cas::collect_manifest_reachable_hashes(*h->store, *hash);
        uint64_t reachableBytes = 0;
        std::vector<std::string> reachHex;
        reachHex.reserve(reachable.size());
        for (const auto& rh : reachable) {
            reachHex.push_back(rh.to_hex());
            if (auto sz = h->store->chunk_size(rh)) reachableBytes += *sz;
        }

        if (auto dirMan = bro::cas::Manifest::deserialize(*raw)) {
            ObjectBuilder out;
            out.set("kind", ev::fromUtf8("dir"));
            out.set("hash", ev::fromUtf8(hash->to_hex()));
            out.set("entries", hostArrayOf(dirMan->entries.size(), [&](size_t i) -> Value {
                const auto& e = dirMan->entries[i];
                ObjectBuilder item;
                item.set("name", ev::fromUtf8(e.name));
                item.set("kind", ev::fromUtf8(bro::cas::to_string(e.kind)));
                item.set("size", ev::fromDouble(static_cast<double>(e.size)));
                item.set("mode", ev::fromDouble(static_cast<double>(e.mode)));
                item.set("mtime", ev::fromDouble(static_cast<double>(e.mtime)));
                item.set("hash", ev::fromUtf8(e.hash.to_hex()));
                if (e.kind == bro::cas::EntryKind::MultiChunkRegular) {
                    if (auto fmRaw = h->store->read_chunk(e.hash)) {
                        if (auto fm = bro::cas::FileManifest::deserialize(*fmRaw)) {
                            item.set("chunkCount", ev::fromDouble(static_cast<double>(fm->chunks.size())));
                        }
                    }
                }
                return item.get();
            }));
            out.set("reachableHashes", hostArrayOf(reachHex.size(), [&](size_t i) -> Value {
                return ev::fromUtf8(reachHex[i]);
            }));
            out.set("reachableBytes", ev::fromDouble(static_cast<double>(reachableBytes)));
            return out.get();
        }

        if (auto fileMan = bro::cas::FileManifest::deserialize(*raw)) {
            ObjectBuilder out;
            out.set("kind", ev::fromUtf8("file"));
            out.set("hash", ev::fromUtf8(hash->to_hex()));
            out.set("totalSize", ev::fromDouble(static_cast<double>(fileMan->total_size)));
            out.set("chunks", hostArrayOf(fileMan->chunks.size(), [&](size_t i) -> Value {
                const auto& c = fileMan->chunks[i];
                ObjectBuilder item;
                item.set("hash", ev::fromUtf8(c.hash.to_hex()));
                item.set("offset", ev::fromDouble(static_cast<double>(c.offset)));
                item.set("size", ev::fromDouble(static_cast<double>(c.size)));
                return item.get();
            }));
            out.set("reachableHashes", hostArrayOf(reachHex.size(), [&](size_t i) -> Value {
                return ev::fromUtf8(reachHex[i]);
            }));
            out.set("reachableBytes", ev::fromDouble(static_cast<double>(reachableBytes)));
            return out.get();
        }

        return ev::null();
    });

    b.def("diff", 2, [](Value self, std::span<const Value> a) -> Value {
        auto* h = unwrapStore(self);
        if (!h || !h->store) return ev::throwTypeError("CasStore.diff: invalid store");
        if (a.size() < 2) return ev::throwTypeError("CasStore.diff(oldHash, newHash): two hashes required");
        auto oldHash = parseHashArg(a[0], "CasStore.diff");
        if (!oldHash) return ev::undefined();
        auto newHash = parseHashArg(a[1], "CasStore.diff");
        if (!newHash) return ev::undefined();

        const auto d = bro::cas::diff_manifests(*h->store, *oldHash, *newHash);
        std::vector<std::string> needed;
        needed.reserve(d.needed_chunks.size());
        for (const auto& ch : d.needed_chunks) needed.push_back(ch.to_hex());

        ObjectBuilder out;
        out.set("empty", ev::fromBool(d.is_empty()));
        out.set("addedFiles", hostArrayOf(d.added_files.size(), [&](size_t i) -> Value {
            return ev::fromUtf8(d.added_files[i]);
        }));
        out.set("modifiedFiles", hostArrayOf(d.modified_files.size(), [&](size_t i) -> Value {
            return ev::fromUtf8(d.modified_files[i]);
        }));
        out.set("deletedFiles", hostArrayOf(d.deleted_files.size(), [&](size_t i) -> Value {
            return ev::fromUtf8(d.deleted_files[i]);
        }));
        out.set("neededChunks", hostArrayOf(needed.size(), [&](size_t i) -> Value {
            return ev::fromUtf8(needed[i]);
        }));
        return out.get();
    });

    b.def("registerRoot", 2, [](Value self, std::span<const Value> a) -> Value {
        auto* h = unwrapStore(self);
        if (!h || !h->store) return ev::throwTypeError("CasStore.registerRoot: invalid store");
        if (a.size() < 2 || !ev::isString(a[0])) {
            return ev::throwTypeError("CasStore.registerRoot(name, hash): arguments required");
        }
        auto hash = parseHashArg(a[1], "CasStore.registerRoot");
        if (!hash) return ev::undefined();
        return ev::fromBool(h->store->register_root(ev::toUtf8(a[0]), *hash));
    });

    b.def("unregisterRoot", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* h = unwrapStore(self);
        if (!h || !h->store) return ev::throwTypeError("CasStore.unregisterRoot: invalid store");
        if (a.empty() || !ev::isString(a[0])) {
            return ev::throwTypeError("CasStore.unregisterRoot(name): name required");
        }
        return ev::fromBool(h->store->unregister_root(ev::toUtf8(a[0])));
    });

    b.def("getRoot", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* h = unwrapStore(self);
        if (!h || !h->store) return ev::throwTypeError("CasStore.getRoot: invalid store");
        if (a.empty() || !ev::isString(a[0])) {
            return ev::throwTypeError("CasStore.getRoot(name): name required");
        }
        auto root = h->store->get_root(ev::toUtf8(a[0]));
        return root ? ev::fromUtf8(root->to_hex()) : ev::null();
    });

    b.def("listRoots", 0, [](Value self, std::span<const Value>) -> Value {
        auto* h = unwrapStore(self);
        if (!h || !h->store) return ev::throwTypeError("CasStore.listRoots: invalid store");
        const auto roots = h->store->list_roots();
        return hostArrayOf(roots.size(), [&](size_t i) -> Value {
            ObjectBuilder item;
            item.set("name", ev::fromUtf8(roots[i].first));
            item.set("hash", ev::fromUtf8(roots[i].second.to_hex()));
            return item.get();
        });
    });

    b.def("collectGarbage", 0, [](Value self, std::span<const Value>) -> Value {
        auto* h = unwrapStore(self);
        if (!h || !h->store) return ev::throwTypeError("CasStore.collectGarbage: invalid store");
        const auto stats = h->store->collect_garbage();
        ObjectBuilder out;
        out.set("bytesReclaimed", ev::fromDouble(static_cast<double>(stats.bytes_reclaimed)));
        out.set("chunksReclaimed", ev::fromDouble(static_cast<double>(stats.chunks_reclaimed)));
        out.set("bytesKept", ev::fromDouble(static_cast<double>(stats.bytes_kept)));
        out.set("chunksKept", ev::fromDouble(static_cast<double>(stats.chunks_kept)));
        return out.get();
    });

    b.def("syncTo", 3, [](Value self, std::span<const Value> a) -> Value {
        auto* src = unwrapStore(self);
        if (!src || !src->store) return ev::throwTypeError("CasStore.syncTo: invalid source store");
        if (a.size() < 2) {
            return ev::throwTypeError("CasStore.syncTo(destStore, rootHash, opts?): arguments required");
        }
        auto* dst = unwrapStore(a[0]);
        if (!dst || !dst->store) {
            return ev::throwTypeError("CasStore.syncTo: destStore must be a CasStore");
        }
        auto rootHash = parseHashArg(a[1], "CasStore.syncTo");
        if (!rootHash) return ev::undefined();

        std::optional<size_t> maxFrames;
        if (a.size() >= 3 && ev::isObject(a[2])) {
            ev::Persistent o(a[2]);
            Value mf = ev::getProperty(o.get(), "maxFrames");
            if (ev::isNumber(mf)) {
                double d = ev::toDouble(mf);
                if (std::isfinite(d) && d >= 1) maxFrames = static_cast<size_t>(d);
            }
        }

        auto [txSender, txReceiver] = bro::cas::MemoryTransport::create_pair();
        if (maxFrames) {
            txSender->set_disconnect_after_sends(*maxFrames);
        }

        std::thread senderThread([&src, txSender]() {
            bro::cas::SyncSender sender(*src->store);
            sender.run(*txSender);
            txSender->close();
        });

        bro::cas::SyncStats stats{};
        bro::cas::SyncReceiver receiver(*dst->store);
        const bool ok = receiver.sync_manifest(*txReceiver, *rootHash, &stats);
        txReceiver->close();
        if (senderThread.joinable()) senderThread.join();

        ObjectBuilder out;
        out.set("ok", ev::fromBool(ok));
        out.set("chunksRequested", ev::fromDouble(static_cast<double>(stats.chunks_requested)));
        out.set("chunksReceived", ev::fromDouble(static_cast<double>(stats.chunks_received)));
        out.set("bytesTransferred", ev::fromDouble(static_cast<double>(stats.bytes_transferred)));
        out.set("manifestsTransferred", ev::fromDouble(static_cast<double>(stats.manifests_transferred)));
        return out.get();
    });
}

Value js_cas_openStore(Value, std::span<const Value> a) {
    if (a.empty() || !ev::isString(a[0])) {
        return ev::throwTypeError("bro.cas.openStore(rootDir, opts?): rootDir string required");
    }
    const std::string resolved = resolveStorePath(ev::toUtf8(a[0]), /*write=*/true);

    bro::cas::StoreOptions opts;
    if (a.size() >= 2 && ev::isObject(a[1])) {
        ev::Persistent o(a[1]);
        Value vr = ev::getProperty(o.get(), "verifyOnRead");
        if (ev::isBool(vr)) opts.verify_on_read = ev::toBool(vr);
    }

    try {
        auto wrapper = std::make_unique<HostCasStore>();
        wrapper->store = std::make_unique<bro::cas::Store>(std::filesystem::path(resolved), opts);
        return g_casStoreClass.createInstance(std::move(wrapper));
    } catch (const std::exception& e) {
        return ev::throwError(e.what());
    }
}

}  // namespace

void installCasApi(Value broRoot) {
    g_casStoreClass.install(
        "CasStore", 0,
        [](Value, std::span<const Value>) -> Value {
            return ev::throwTypeError("CasStore: use bro.cas.openStore(rootDir)");
        },
        decorateCasStore);

    ev::Persistent root(broRoot);
    Value existing = ev::getProperty(root.get(), "cas");
    ObjectBuilder casObj(ev::isObject(existing) ? existing : ev::createObject());
    casObj.set("available", ev::fromBool(true));
    casObj.set("simdDegree", ev::fromDouble(static_cast<double>(bro::cas::blake3_simd_degree())));
    casObj.def("hash", 1, &js_cas_hash);
    casObj.def("chunk", 2, &js_cas_chunk);
    casObj.def("openStore", 2, &js_cas_openStore);
    casObj.set("CasStore", g_casStoreClass.constructor());
    ev::setProperty(root.get(), "cas", casObj.get());
}

}  // namespace bro::bronze_host
