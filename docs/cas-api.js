/**
 * =============================================================================
 * bro.cas — Content-Addressed Storage, FastCDC, Merkle DAG & Delta Sync (brocas)
 * =============================================================================
 *
 * Exposes `brocas` directly to JavaScript (main realm and Workers): SIMD
 * BLAKE3 hashing, Gear-hashed FastCDC content-defined chunking, sharded atomic
 * content-addressed stores with mark-and-sweep GC, canonical Merkle DAG
 * directory manifests, structural manifest diffs, and resumable `BRCA` delta
 * sync between stores.
 *
 * Pure hashing and chunking (`bro.cas.hash`, `bro.cas.chunk`) require no
 * filesystem permissions. `bro.cas.openStore`, `ingestDir`, and `checkoutDir`
 * enforce the app's path access policy (writes inside `bro.app.cacheDir` /
 * `bro.app.dataDir` require no `files` grant).
 *
 * @example
 *   const store = bro.cas.openStore(bro.app.cacheDir + '/vault');
 *   const root = store.ingestDir(workDir);
 *   store.registerRoot('v1', root);
 *   const info = store.inspectManifest(root);
 */

/**
 * FastCDC variable-size chunking options.
 * @typedef {Object} CasChunkOptions
 * @property {number} [minSize=16384] - Minimum chunk size in bytes
 * @property {number} [avgSize=65536] - Target average chunk size in bytes
 * @property {number} [maxSize=262144] - Maximum chunk size in bytes
 * @property {number} [normalization=1] - FastCDC normalization level
 */

/**
 * One FastCDC chunk descriptor.
 * @typedef {Object} CasChunkInfo
 * @property {string} hash - 64-char BLAKE3 hex digest
 * @property {number} offset - Byte offset in the input buffer
 * @property {number} size - Chunk byte length
 */

/**
 * Options for opening a `CasStore`.
 * @typedef {Object} CasStoreOptions
 * @property {boolean} [verifyOnRead=true] - Re-hash chunks on read to detect corruption
 */

/**
 * Options for `store.ingestDir`.
 * @typedef {Object} CasIngestOptions
 * @property {number} [chunkThreshold=65536] - Files larger than this are FastCDC multi-chunked
 * @property {number} [minSize=16384]
 * @property {number} [avgSize=65536]
 * @property {number} [maxSize=262144]
 * @property {number} [normalization=1]
 */

/**
 * Options for `store.checkoutDir`.
 * @typedef {Object} CasCheckoutOptions
 * @property {boolean} [restorePermissions=true]
 * @property {boolean} [restoreMtime=true]
 * @property {boolean} [restoreSymlinks=true]
 */

/**
 * Result of `store.checkoutDir`.
 * @typedef {Object} CasCheckoutStats
 * @property {boolean} ok
 * @property {number} filesCreated
 * @property {number} dirsCreated
 * @property {number} symlinksCreated
 * @property {number} totalBytes
 */

/**
 * Entry inside a deserialized directory manifest (`store.inspectManifest`).
 * @typedef {Object} CasManifestEntry
 * @property {string} name
 * @property {string} kind - 'Regular' | 'Directory' | 'Symlink' | 'MultiChunkRegular'
 * @property {number} size
 * @property {number} mode
 * @property {number} mtime
 * @property {string} hash
 * @property {number} [chunkCount] - Present for MultiChunkRegular entries
 */

/**
 * Result of `store.inspectManifest`.
 * @typedef {Object} CasManifestInfo
 * @property {'dir'|'file'} kind
 * @property {string} hash
 * @property {Array<CasManifestEntry>} [entries]
 * @property {number} [totalSize]
 * @property {Array<CasChunkInfo>} [chunks]
 * @property {Array<string>} reachableHashes
 * @property {number} reachableBytes
 */

/**
 * Result of `store.diff`.
 * @typedef {Object} CasManifestDiff
 * @property {boolean} empty
 * @property {Array<string>} addedFiles
 * @property {Array<string>} modifiedFiles
 * @property {Array<string>} deletedFiles
 * @property {Array<string>} neededChunks
 */

/**
 * Result of `store.collectGarbage`.
 * @typedef {Object} CasGCStats
 * @property {number} bytesReclaimed
 * @property {number} chunksReclaimed
 * @property {number} bytesKept
 * @property {number} chunksKept
 */

/**
 * Options for `store.syncTo`.
 * @typedef {Object} CasSyncOptions
 * @property {number} [maxFrames] - Optional disconnect-after-N-frames fault injection for testing resumable sync
 */

/**
 * Result of `store.syncTo`.
 * @typedef {Object} CasSyncStats
 * @property {boolean} ok
 * @property {number} chunksRequested
 * @property {number} chunksReceived
 * @property {number} bytesTransferred
 * @property {number} manifestsTransferred
 */

/**
 * A two-level sharded, atomic content-addressed chunk and Merkle manifest store.
 * Created via `bro.cas.openStore(rootDir, opts?)`.
 */
class CasStore {
  /**
   * Absolute path of the store root directory.
   * @readonly
   * @type {string}
   */
  rootDir;

  /**
   * Store a raw chunk (TypedArray, ArrayBuffer, or UTF-8 string) and return its BLAKE3 hex hash.
   * @param {(Uint8Array|ArrayBuffer|string)} data
   * @returns {string}
   */
  putChunk(data) {}

  /**
   * Check whether a chunk exists in the store.
   * @param {string} hash
   * @returns {boolean}
   */
  hasChunk(hash) {}

  /**
   * Return the stored chunk byte size, or null if absent.
   * @param {string} hash
   * @returns {(number|null)}
   */
  chunkSize(hash) {}

  /**
   * Read a chunk's bytes (verifying BLAKE3 if `verifyOnRead` is enabled), or null if absent.
   * @param {string} hash
   * @returns {(Uint8Array|null)}
   */
  readChunk(hash) {}

  /**
   * List all 64-character chunk hashes currently stored.
   * @returns {Array<string>}
   */
  listChunks() {}

  /**
   * Ingest a directory tree into the store as canonical Merkle manifests + FastCDC chunks.
   * @param {string} dirPath
   * @param {CasIngestOptions} [opts]
   * @returns {string} Root manifest hash
   */
  ingestDir(dirPath, opts) {}

  /**
   * Materialize a root manifest tree into `targetDir`.
   * @param {string} rootHash
   * @param {string} targetDir
   * @param {CasCheckoutOptions} [opts]
   * @returns {CasCheckoutStats}
   */
  checkoutDir(rootHash, targetDir, opts) {}

  /**
   * Deserialize a directory or multi-chunk file manifest and enumerate all reachable hashes.
   * @param {string} rootHash
   * @returns {(CasManifestInfo|null)}
   */
  inspectManifest(rootHash) {}

  /**
   * Compute the structural file & chunk delta between two root manifests.
   * @param {string} oldRootHash
   * @param {string} newRootHash
   * @returns {CasManifestDiff}
   */
  diff(oldRootHash, newRootHash) {}

  /**
   * Pin a named GC root pointing to `rootHash`.
   * @param {string} name
   * @param {string} rootHash
   * @returns {boolean}
   */
  registerRoot(name, rootHash) {}

  /**
   * Remove a named GC root.
   * @param {string} name
   * @returns {boolean}
   */
  unregisterRoot(name) {}

  /**
   * Look up a named GC root hash, or null if not registered.
   * @param {string} name
   * @returns {(string|null)}
   */
  getRoot(name) {}

  /**
   * List all registered roots as `{ name, hash }` objects.
   * @returns {Array<{name: string, hash: string}>}
   */
  listRoots() {}

  /**
   * Mark reachable chunks from all registered roots and sweep unreferenced chunks.
   * @returns {CasGCStats}
   */
  collectGarbage() {}

  /**
   * Delta-sync `rootHash` from this store into `destStore` over the `BRCA` wire
   * protocol (`MemoryTransport`). Calling again after an interruption resumes
   * without re-downloading chunks already present in `destStore`.
   * @param {CasStore} destStore
   * @param {string} rootHash
   * @param {CasSyncOptions} [opts]
   * @returns {CasSyncStats}
   */
  syncTo(destStore, rootHash, opts) {}
}

/**
 * Always true in `bro`.
 * @readonly
 * @type {boolean}
 */
bro.cas.available;

/**
 * Active BLAKE3 SIMD lane degree on this CPU (e.g. 8 on AVX2, 16 on AVX-512, 4 on NEON/SSE).
 * @readonly
 * @type {number}
 */
bro.cas.simdDegree;

/**
 * Compute the 64-character BLAKE3 hex digest of a TypedArray, ArrayBuffer, or UTF-8 string.
 * @param {(Uint8Array|ArrayBuffer|string)} data
 * @returns {string}
 */
bro.cas.hash = function(data) {};

/**
 * Split a buffer or string into FastCDC variable-size chunks and hash each chunk.
 * @param {(Uint8Array|ArrayBuffer|string)} data
 * @param {CasChunkOptions} [opts]
 * @returns {Array<CasChunkInfo>}
 */
bro.cas.chunk = function(data, opts) {};

/**
 * Open or initialize a `CasStore` at `rootDir`.
 * @param {string} rootDir
 * @param {CasStoreOptions} [opts]
 * @returns {CasStore}
 */
bro.cas.openStore = function(rootDir, opts) {};

bro.cas.CasStore = CasStore;
