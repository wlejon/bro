// Verify bro.cas (BLAKE3, FastCDC, Merkle DAG store, GC, and resumable BRCA delta sync).
const fs = require('fs');
const os = require('os');
const path = require('path');

assert(bro.cas && bro.cas.available === true, 'bro.cas must be available');
assert(typeof bro.cas.simdDegree === 'number' && bro.cas.simdDegree >= 1, 'simdDegree valid: ' + bro.cas.simdDegree);

// 1. BLAKE3 hashing
const h1 = bro.cas.hash('hello brocas');
const h2 = bro.cas.hash(new TextEncoder().encode('hello brocas'));
assert(h1.length === 64 && h1 === h2, 'BLAKE3 hash matches across string & Uint8Array');

// 2. FastCDC shift-resilient chunking
const bufA = new Uint8Array(180 * 1024);
let seed = 0x12345678;
for (let i = 0; i < bufA.length; i++) {
    seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
    bufA[i] = (seed >>> 24) & 0xff;
}
const chunksA = bro.cas.chunk(bufA, { minSize: 4096, avgSize: 16384, maxSize: 65536 });
assert(chunksA.length >= 4, 'FastCDC produced multiple chunks: ' + chunksA.length);

// Insert 48 bytes near the start — FastCDC should re-sync and keep most downstream chunks identical
const bufB = new Uint8Array(bufA.length + 48);
bufB.set(bufA.subarray(0, 2048), 0);
for (let i = 0; i < 48; i++) bufB[2048 + i] = (i * 7) & 0xff;
bufB.set(bufA.subarray(2048), 2048 + 48);
const chunksB = bro.cas.chunk(bufB, { minSize: 4096, avgSize: 16384, maxSize: 65536 });
const setA = new Set(chunksA.map((c) => c.hash));
const reused = chunksB.filter((c) => setA.has(c.hash)).length;
assert(reused >= Math.floor(chunksB.length * 0.5),
    `FastCDC reused ${reused}/${chunksB.length} chunks after 48-byte insertion`);

// 3. Store: ingestDir, inspectManifest, diff, checkoutDir, GC, and resumable syncTo
const tmpRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'bro_cas_test_'));
const workDir = path.join(tmpRoot, 'project');
const outDir = path.join(tmpRoot, 'checkout');
const storeDirA = path.join(tmpRoot, 'storeA');
const storeDirB = path.join(tmpRoot, 'storeB');
fs.mkdirSync(workDir, { recursive: true });
fs.writeFileSync(path.join(workDir, 'asset.bin'), Buffer.from(bufA));
fs.writeFileSync(path.join(workDir, 'scene.json'), JSON.stringify({ version: 1 }));

const storeA = bro.cas.openStore(storeDirA);
const root1 = storeA.ingestDir(workDir, { chunkThreshold: 8192, minSize: 4096, avgSize: 16384, maxSize: 65536 });
assert(root1.length === 64, 'root1 hash');
assert(storeA.registerRoot('v1', root1) === true, 'registerRoot v1');

const info1 = storeA.inspectManifest(root1);
assert(info1 && info1.kind === 'dir' && info1.entries.length === 2, 'inspectManifest dir entries');
assert(info1.reachableHashes.length >= chunksA.length + 2, 'reachable hashes');

// Modify project and ingest v2
fs.writeFileSync(path.join(workDir, 'asset.bin'), Buffer.from(bufB));
fs.writeFileSync(path.join(workDir, 'extra.txt'), 'new file in v2');
const root2 = storeA.ingestDir(workDir, { chunkThreshold: 8192, minSize: 4096, avgSize: 16384, maxSize: 65536 });
assert(storeA.registerRoot('v2', root2) === true, 'registerRoot v2');

const diff = storeA.diff(root1, root2);
assert(!diff.empty, 'diff non-empty');
assert(diff.addedFiles.includes('extra.txt'), 'added extra.txt');
assert(diff.modifiedFiles.includes('asset.bin'), 'modified asset.bin');

// Checkout v1 and verify exact content restored
const co = storeA.checkoutDir(root1, outDir);
assert(co.ok && co.filesCreated === 2, 'checkoutDir ok: ' + JSON.stringify(co));
assert(JSON.parse(fs.readFileSync(path.join(outDir, 'scene.json'), 'utf8')).version === 1, 'restored v1 scene.json');
assert(!fs.existsSync(path.join(outDir, 'extra.txt')), 'v1 has no extra.txt');

// Resumable delta sync with simulated drop
const storeB = bro.cas.openStore(storeDirB);
const drop = storeA.syncTo(storeB, root2, { maxFrames: 6 });
assert(drop.ok === false && (drop.chunksReceived >= 1 || drop.manifestsTransferred >= 1), 'interrupted sync received partial data: ' + JSON.stringify(drop));
const resumed = storeA.syncTo(storeB, root2);
assert(resumed.ok === true, 'resumed sync completed: ' + JSON.stringify(resumed));
assert(storeB.hasChunk(root2), 'storeB has root2');
const secondSync = storeA.syncTo(storeB, root2);
assert(secondSync.ok === true && secondSync.chunksRequested === 0, 'already-synced store requests 0 chunks');

// Mark-and-sweep GC after removing v1 root
assert(storeA.unregisterRoot('v1') === true, 'unregister v1');
const gc = storeA.collectGarbage();
assert(gc.chunksReclaimed >= 1 && gc.chunksKept >= 1, 'GC reclaimed unreferenced chunks: ' + JSON.stringify(gc));

fs.rmSync(tmpRoot, { recursive: true, force: true });
console.log('test_bro_cas OK');
