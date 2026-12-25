// ============================================================================
// bro.table: off-heap chunked columnar store & brass JIT query engine
// ============================================================================
//
// An off-heap, chunk-oriented columnar table (`brotable::Table`; the binding is
// brotable's own `brotable_api`, `src/api/`, with the tensor members added by
// bro's `src/bronze_host/host_table_tensor.cpp`) with:
// - 4096-row fixed-capacity chunks (`bro.table.CHUNK_ROWS`) for zero-copy
//   TypedArray views whose backing pointers never move during appends.
// - Copy-on-write immutable snapshots (`TableSnapshot`) with O(1) refcounted
//   zero-copy sharing across threads and Worker `postMessage`.
// - Typed expression builder IR (`bro.table.col`, arithmetic/math/bitwise,
//   comparisons, dict/string predicates, conditionals) compiled by `brass` JIT
//   into register-native chunk kernels and run in parallel across chunks.
// - Secondary hash indexes (`createIndex`), grouped/ungrouped aggregates,
//   bounded top-K sorting, inner/left hash joins, and in-place updates/deletes.
//
// Column types:
//   'i32'    Int32Array      signed 32-bit integer
//   'u32'    Uint32Array     unsigned 32-bit integer
//   'i64'    BigInt64Array   signed 64-bit integer
//   'u64'    BigUint64Array  unsigned 64-bit integer (literal: bro.table.u64(x))
//   'f32'    Float32Array    32-bit float
//   'f64'    Float64Array    64-bit float
//   'bool'   Uint8Array      1-byte boolean (0/1)
//   'dict'   Uint32Array     interned string IDs (zero-copy decoded via dict)
//   'string' (no view)       per-chunk UTF-8 arena + {offset, len} spans
//   'timestamp' Float64Array milliseconds since 1970 UTC, as Date.now() gives them
//   'date'      Float64Array the same, of a day's midnight
//
// The two kinds of time are f64 columns that know what they are: queries,
// indexes and kernels treat them as numbers, and tbl.schema, files and the
// results of select, groupBy, min, max, lag and lead keep the type. Arithmetic
// on them gives a plain f64.
//
// ----------------------------------------------------------------------------
// Creation & Mutation
// ----------------------------------------------------------------------------
//   const q = bro.table;
//   const tbl = q.create({
//       id: 'i32',
//       kind: 'dict',
//       hp: 'f32',
//       score: 'f64',
//       active: 'bool',
//       name: 'string',
//   });
//   // Or ordered schema array: q.create([['id', 'i32'], ['hp', 'f32']])
//
//   tbl.insert({ id: 1, kind: 'hero', hp: 100, score: 42.5, active: true, name: 'A' });
//   tbl.insert({ id: 2, kind: 'npc', hp: null, score: 0, active: false, name: null }); // nullable!
//   tbl.insertMany([ ...rows ]);
//   tbl.insertMany({ id: new Int32Array(...), hp: new Float32Array(...) }); // columnar fast path
//   tbl.updateRow(aliveIdx, { hp: 90 });
//   tbl.removeRow(aliveIdx);
//   tbl.compact(); // packs tombstones, shrinks string arenas, rebuilds indexes
//   tbl.clear();   // empties all chunks and indexes
//   const copy = tbl.clone(); // independent COW table copy preserving schema + indexes
//   const s = tbl.stats();    // { rowCount, allocatedRows, tombstoneCount, fixedBytes, stringArenaBytes, nullBitmapBytes, totalBytes, tombstoneRatio, ... }
//   const denseCol = tbl.columnArray('hp'); // contiguous TypedArray when dense, or Array when nullable/string/dict
//   const { values, missing } = tbl.columnData('hp'); // always typed arrays (TableSnapshot too)
//   // values: the type's own TypedArray, NaN (f32, f64) or 0 where missing; missing: Uint8Array of 1s
//   // for the missing rows, or null when there are none.
//   const { values: codes, names } = tbl.columnData('kind'); // dict and string: Uint32Array into names,
//   //                                                          0xFFFFFFFF where missing
//
// ----------------------------------------------------------------------------
// Secondary Indexes, Views & Snapshots
// ----------------------------------------------------------------------------
//   tbl.createIndex('id');
//   const view = tbl.chunkColumnView(0, 'hp'); // zero-copy Float32Array (COW-pinned)
//   const snap = tbl.snapshot();               // immutable COW TableSnapshot
//   worker.postMessage({ snap });              // zero-copy O(1) transfer/share
//
// ----------------------------------------------------------------------------
// Query Builder IR & Execution (compiled by brass JIT + CompiledPlanCache)
// ----------------------------------------------------------------------------
//   // Prefix style OR fluent Expr method chaining, plus { col: value } equality:
//   const res = tbl.query()
//       .where(q.and(q.gt('hp', 50), q.eq('kind', 'hero')))
//       .select({ id: 'id', doubled: q.col('hp').mul(2).add(q.col('score')) })
//       .orderBy('doubled', 'desc')
//       .limit(20)
//       .offset(0)
//       .run(); // returns off-heap Table
//
//   // Grouping & Aggregates:
//   const agg = tbl.query()
//       .where({ active: true })
//       .groupBy('kind')
//       .agg({ cnt: q.count(), totalScore: q.sum('score'), avgHp: q.avg('hp') })
//       .orderBy('totalScore', 'desc')
//       .toArray();
//
//   // Joins ('join' = inner join, 'leftJoin' = left outer join):
//   const joined = leftTbl.query()
//       .join(rightTbl, 'kind', 'kind_name') // or composite keys: ['k1','k2'], ['r1','r2']
//       .select({ id: 'left.id', bonus: 'right.bonus' })
//       .run();
//
//   // Text predicates, as q.op(expr, text) or expr.op(text); a null cell matches none:
//   //   contains, icontains (ASCII letters of either case alike), startsWith, endsWith
//   tbl.query().where(q.icontains('name', 'goblin')).toArray();
//
//   // Nullability helpers & null-skipping aggregates:
//   //   q.isNull(expr) / expr.isNull(), q.isNotNull(expr) / expr.isNotNull(),
//   //   q.coalesce(expr, fallback) / expr.coalesce(fallback)
//   //   q.count() counts all rows (`COUNT(*)`); q.count(col('hp')) counts non-null cells!
//
//   // Bulk in-place JIT & indexed/spatial mutations:
//   tbl.updateWhere(q.lt('hp', 20), { hp: q.col('hp').add(10), active: false });
//   tbl.deleteWhere(q.eq('active', false));
//   tbl.query().whereInRadius('pos', [10, 20], 15).update({ hp: 100 });
//   tbl.query().whereInAABB('pos', [0, 0], [5, 5]).remove();
//
//   // JIT cache inspection:
//   const { hits, misses, entries } = bro.table.jitCacheStats();
//   bro.table.clearJitCache();
//
// ----------------------------------------------------------------------------
// SIMD Vectorization (256-bit AVX2 / 128-bit), Aggregations & Explain
// ----------------------------------------------------------------------------
//   // Eligible filter predicates (`i32/u32/f32/i64/f64/dict`, including uniform-width
//   // vector arithmetic) and ungrouped numeric aggregations (`count`, `sum`, `min`,
//   // `max`, `avg`) compile to 256-bit AVX2 (or 128-bit SSE2 fallback) brass kernels.
//   // Chunks containing null values automatically fall back per-chunk while dense chunks stay SIMD.
//   const stats = tbl.query()
//       .agg({ cnt: q.count(), total: q.sum('score'), avg: q.avg('score') })
//       .runWithStats();
//   // stats = { table, usedJit, usedSimd, simdWidth, usedJitAgg, usedIndex, usedRangeIndex, usedSpatialIndex }
//
//   const plan = tbl.query().where(q.gt('hp', 50)).explain();
//   // plan = { ok, strategy, willUseJit, willUseSimd, simdWidth, willUseIndex, hasNullsInPlanCols, indexColumn, ... }
//
// ----------------------------------------------------------------------------
// Range Indexes & 2D/3D Spatial Indexes
// ----------------------------------------------------------------------------
//   tbl.createRangeIndex('score');
//   tbl.hasRangeIndex('score');
//   tbl.dropRangeIndex('score');
//   // Accelerates `<`, `<=`, `>`, `>=`, range combinations, and Top-K `orderBy('score').limit(K)`.
//
//   tbl.createSpatialIndex('pos', ['x', 'y'], 16.0);       // 2D grid
//   tbl.createSpatialIndex('pos3d', ['x', 'y', 'z'], 16.0); // 3D grid
//   tbl.hasSpatialIndex('pos');
//   tbl.dropSpatialIndex('pos');
//
//   const inBox = tbl.query().whereInAABB('pos', [0, 0], [50, 50]).run();
//   const inBall = tbl.query().whereInRadius('pos3d', [10, 20, 5], 25.0).run();
//   const kNear = tbl.nearest('pos', [10, 20], 5, 100.0); // includes `_distance` column
//   // `.nearest(...)` also works directly on TableSnapshot.
//
// ----------------------------------------------------------------------------
// Binary Persistence (.brotable v3) & Zero-Copy OS mmap (including Indexes)
// ----------------------------------------------------------------------------
//   tbl.save('world/entities.brotable');     // streaming 4 MiB atomic write (.brotable v3 + aligned binary Hash/Range/Spatial indexes + meta/payload FNV-1a checksums)
//   const bytes = tbl.toBytes();             // Uint8Array (.brotable v3, 64B aligned columns, null bitmaps, & secondary indexes)
//
//   const loaded = bro.table.load('world/entities.brotable'); // loads v1/v2/v3 with full checksum verification
//   const fromBuf = bro.table.fromBytes(bytes);
//
//   const snap = bro.table.mmap('world/entities.brotable'); // snap.isMapped === true, stats().mappedIndexes > 0
//   // Instantaneous O(1) open (verifies metadata checksum; pass `{ verify: true }` for full payload checksum).
//   // Columns, null bitmaps, HashIndex, RangeIndex, & SpatialIndex all read directly from OS mapped pages with 0 heap index rebuilds.
//   const mut = snap.toTable();              // COW materialized mutable copy
//   snap.close();                            // releases file mapping handle deterministically
//
// ----------------------------------------------------------------------------
// Per-Chunk Dirty Tracking & Incremental ReactiveQuery
// ----------------------------------------------------------------------------
//   tbl.structureVersion;
//   tbl.chunkId(0);           // process-unique id of chunk 0, stable while eviction shifts indices
//   tbl.chunkDirtyVersion(0);
//   tbl.dirtyChunksSince(prevVersion);
//   tbl.markChunkDirty(chunkIdx);
//
//   const rq = tbl.query().where(q.gt('hp', 50)).reactive(); // supports filters, groupBy/agg, and inner/left join
//   rq.onChange((ev) => { /* ev: { table, changed, version, recomputedChunks, reusedChunks, usedIncrementalAgg, usedIncrementalJoin } */ });
//   tbl.updateRow(5000, { hp: 200 });
//   if (rq.dirty()) {
//       const res = rq.refresh(); // only recomputes dirty chunks!
//   }
//   rq.dispose();
//
// ----------------------------------------------------------------------------
// Joins, Pivot & Resampling (on Table and TableSnapshot, each a new Table)
// ----------------------------------------------------------------------------
//   a.join(b, { on: 'id' });                                  // or just 'id', or ['k1', 'k2']
//   a.join(b, { leftOn: 'id', rightOn: 'user', how: 'outer', suffix: '_right' });
//   // how: 'inner' (default), 'left', 'right', 'outer', 'semi' (rows of a that match), 'anti' (that do not).
//   // The left's columns, then the right's without its keys, `suffix` added to a name the left has.
//   // A missing key matches nothing (Query.join matches missing with missing).
//
//   trades.joinAsof(quotes, { on: 'time', by: 'symbol', tolerance: '5s' });
//   // each left row with the one right row nearest before it. direction: 'backward' (default), 'forward',
//   // 'nearest'; tolerance: a number in the units of `on`, or a length; allowExact: false leaves out equal
//   // times; leftOn/rightOn, leftBy/rightBy, suffix. Neither side need be sorted.
//
//   sales.pivot({ index: 'day', columns: 'shop', values: 'total', reduce: 'sum' });
//   // a row per index, a column per value of `columns` in rising order (a missing one is named "null").
//   // reduce: first (default), last, min, max, sum, mean, count; maxColumns: 4096; index defaults to
//   // all the other columns.
//   wide.unpivot({ index: 'day', columns: ['a', 'b'], name: 'name', value: 'value', dropMissing: false });
//
//   ticks.resample({ on: 'time', every: '5m', by: 'symbol', empty: false,
//                    columns: { open: ['price', 'first'], high: ['price', 'max'], price: 'mean', count: 'count' } });
//   // every: milliseconds, or a whole number and ms, s, m, h, d, w (from Monday), mo, q or y, in UTC.
//   // columns: { name: [column, reduction] }, or { column: reduction }; 'count' of a name no column has
//   // counts rows. empty: true also gives the steps without rows, between each group's first and last.
//
// ----------------------------------------------------------------------------
// CSV, Parquet, Compression & Bundles
// ----------------------------------------------------------------------------
//   const t = bro.table.fromCSV(textOrBytes, { delimiter: ',', header: true });  // fromCSVFile(path, opts)
//   // quote, skipRows, maxRows, inferSampleRows (2048), dictMaxCardinality, schema: { name: type }.
//   // Types come from the first inferSampleRows rows. Empty, NA, N/A, null, NaN and None are missing.
//   // Dates: 2024-03-05, 2024-03-05T14:30:00.5+01:00 (UTC without a zone), and 05/03/2024 when the rows
//   // settle whether day or month comes first; dateOrder: 'day' | 'month' says so, else it stays text.
//   // detectDates: false leaves all of them text.
//   const { table, columns } = bro.table.explainCSV(textOrBytes, opts);          // explainCSVFile(path, opts)
//   // columns: [{ name, type, reason, values, missing, refused, firstRefused? }]; refused counts the values
//   // after the sample that the type cannot hold, which are missing in the table.
//
//   bro.table.fromParquet(bytes, { columns: ['a', 'b'], maxRows, stringAsDict, skipLists }); // fromParquetFile(path)
//   // Reads dates, timestamps (INT96 too), decimals (as f64), unsigned and half-float types, every plain,
//   // dictionary, delta and byte-stream-split encoding, and snappy, gzip, zstd, brotli and lz4. Fields of
//   // structs are named 'a.b'. Lists are refused; skipLists leaves them out.
//   tbl.saveParquet(path, { compress: 'zstd' }); tbl.toParquetBytes(opts);
//   // compress: 'none', 'lz4', 'gzip', 'zstd' or 'brotli'; rowGroupRows.
//
//   tbl.save(path, { compress: true }); tbl.toBytes({ compress: true });         // .brotable v4, lz4
//   bro.table.saveBundle(path, { units: tbl, map: snap }); bro.table.loadBundle(path); bro.table.mmapBundle(path);
//
// ----------------------------------------------------------------------------
// bro.kernel & bro.tensor Zero-Copy / Bulk Interop
// ----------------------------------------------------------------------------
//   // bro.kernel:
//   const kb = tbl.chunkKernelBuffer(0, 'hp');   // zero-copy Host KernelBuffer (COW-detached)
//   const packed = tbl.toKernelBuffer('hp', { residency: 'host' }); // or 'shared'/'gpu'
//   const aos = tbl.packToKernelBuffer(['x', 'y', 'z', 's'], { layout: 'aos', dtype: 'f32', strideFloats: 4, residency: 'gpu' });
//   // Pair `aos` with InstancedMeshNode setShader + setShaderBuffer + setInstanceCullSpheres + setCullBounds.
//   tbl.unpackFromKernelBuffer(['x', 'y'], aos, { layout: 'aos', strideFloats: 4 });
//   tbl.readFromKernelBuffer(0, 'hp', kb);       // or tbl.readFromKernelBuffer('hp', packed)
//   tbl.notifyColumnUpdated('hp');               // rebuilds indexes after direct chunkKernelBuffer writes
//   // residency 'gpu' / 'shared' makes the buffer on the GPU bro.kernel dispatches on; a Worker has
//   // none (its bro.kernel.gpu is false), so there they throw and a default residency is 'host'.
//
//   // Pack specs: { layout: 'aos' | 'soa', strideBytes?, fields: [name | { col, dtype, scale, bias, byteOffset }] }
//   // (dtype 'f32' (default) / 'f64' / 'i32' / 'u32'; each value is written as value * scale + bias).
//   // Every pack answers { ok, rowsPacked, bytesWritten, strideBytes, chunksTouched }; Table and TableSnapshot both have them.
//   const spec = { layout: 'aos', fields: ['x', 'y', 'z', { col: 'hp', scale: 0.01 }] };
//   tbl.packInto(float32Array, spec);                        // every alive row, into a caller TypedArray
//   tbl.packDirtyInto(float32Array, sinceVersion, spec);     // only chunks with dirtyVersion > sinceVersion
//   tbl.packDirtyToKernelBuffer(sinceVersion, spec, kb);     // AoS; a GPU buffer gets each dirty chunk's slice uploaded
//   tbl.packChunkToKernelBuffer(chunkIdx, dstRowOffset, spec, kb); // one chunk's alive rows at a row slot (fixed-slot GPU rings)
//
//   // bro.tensor & zero-copy SharedBuffer / SceneGraph ECS:
//   const t = tbl.toTensor(['x', 'y'], { dtype: 'f32', device: 'cpu', out: existingTensor });
//   const t2 = bro.table.fromTensor(t, ['x', 'y']);
//   const shared = tbl.packToShared(['vx', 'vy', 'vz', 'r', 'g', 'b'], { dtype: 'f32', out: prevShared });
//   // shared: { buffer: KernelBuffer, tensor: GpuTensor, rows, cols, byteLength, zeroCopy, why? }
//   const written = tbl.unpackFromShared(shared, ['vx', 'vy', 'vz', 'r', 'g', 'b'], { stride: 6 });
//   const inst = tbl.syncToInstancedMesh(instNode, { buffer: prevBuf, scale: 0.25, posCols: ['px','py','pz'], quatCols: ['qx','qy','qz','qw'], colorCols: ['r','g','b','a'] });
//   const splat = tbl.syncToGaussianSplat(splatNode, { buffer: prevBuf, scale: 0.1, opacity: 0.9 });
//
// ----------------------------------------------------------------------------
// Streaming Ingest & Ring-Buffer Tables
// ----------------------------------------------------------------------------
//   // Rows staged into chunks off the table; a drain moves the published chunks in.
//   const st = bro.table.createStream({ t: 'f64', x: 'f32', y: 'f32' },
//       { maxChunks: 64,            // ring: the drained Table keeps the newest 64 chunks (0 = unbounded)
//         maxPendingChunks: 64,     // bounded producer -> consumer queue
//         dropOnOverflow: false }); // true: drop rows when the queue is full instead of waiting
//   st.pushRow({ t: 0, x: 1, y: 2 });                      // or a positional array
//   st.pushTypedBatch(n, { t: f64s, x: f32s, y: f32s });   // n rows of typed columns; answers rows taken
//   st.flush();                                            // publish the partly filled chunk
//   const added = st.drain(tbl);                           // rows moved into tbl
//   const snap = st.drainAndSnapshot(tbl);                 // drain, then snapshot
//   st.stats();  // { rowsPushed, rowsPublished, chunksPublished, chunksEvicted, droppedRows, pendingChunks }
//
//   tbl.appendZeroCopyChunk(rowCount, { t: f64s, x: f32s }); // read-only chunk over the arrays' buffers (no string columns)
//   tbl.evictOldestChunks(4);                                // drop chunks from the front; answers how many
//   tbl.restoreRow({ chunkIdx, rowIdx }, row);               // put a row back at its location (undo)
//
// ----------------------------------------------------------------------------
// Arrow IPC
// ----------------------------------------------------------------------------
//   const bytes = tbl.toArrowIpc();            // Uint8Array, Arrow IPC stream (TableSnapshot too)
//   tbl.saveArrowIpc('out/entities.arrow');
//   const t1 = bro.table.fromArrowIpc(bytes);  // Table
//   const t2 = bro.table.loadArrowIpc('out/entities.arrow');
//   const s3 = bro.table.mmapArrowIpc('out/entities.arrow'); // TableSnapshot over the mapped file
//   // Reads files of other writers: dates, timestamps, decimals (as f64), 8- and 16-bit integers, large and
//   // view strings, dictionaries of text with any index type, and lz4 or zstd bodies. Lists, structs and
//   // maps are refused by name. Mapped columns stay in the file unless they need converting (times,
//   // strings, booleans, columns with nulls).
//
// ----------------------------------------------------------------------------
// Window Functions & Derived Columns
// ----------------------------------------------------------------------------
//   // Answers a new Table: the input's columns plus one per spec (Table and TableSnapshot).
//   const w = tbl.evaluateWindows([
//       { op: 'rowNumber', alias: 'n', partitionBy: 'kind', orderBy: { by: 'score', desc: true } },
//       { op: 'lag', col: 'hp', alias: 'prevHp', partitionBy: ['kind'], orderBy: 't', offset: 1, defaultValue: 0 },
//       { op: 'rollingAvg', col: 'hp', alias: 'hpAvg', orderBy: 't', framePreceding: 9, frameFollowing: 0 },
//   ]);
//   // ops: rowNumber, rank, denseRank, lag, lead, delta, cumSum, rollingSum/Avg/Min/Max (snake_case accepted)
//
//   const d = tbl.materializeDerived([
//       { name: 'speed', type: 'f32', expr: q.sqrt(q.col('vx').mul(q.col('vx')).add(q.col('vy').mul(q.col('vy')))) },
//   ], { jit: true });   // a new Table with the expression columns appended
//
// ----------------------------------------------------------------------------
// Timelines (tick history over a live Table)
// ----------------------------------------------------------------------------
//   const tl = bro.table.createTimeline(tbl, { keyframeInterval: 64, maxTicks: 0 });
//   // keyframeInterval: a full COW keyframe every N commits; maxTicks > 0 keeps only the newest N ticks.
//   const loc = tl.appendRow({ id: 7, hp: 100 });     // tracked mutations: { chunkIdx, rowIdx }
//   tl.updateCell(loc, 'hp', 90);
//   tl.removeRow(loc);
//   tl.commit(tick, 'tag');                           // the staged mutations become tick `tick` (non-decreasing)
//   tl.commitSnapshot(tick);                          // or diff the live table against the last tick (after bulk writes)
//   tl.tickCount; tl.minTick; tl.maxTick; tl.liveTable;
//   const past = tl.snapshotAt(tick);                 // TableSnapshot at the latest tick <= tick (scrub cache)
//   const edit = tl.materializeAt(tick);              // mutable Table at that tick
//   const pastT = tl.toTensorAt(tick, ['px', 'py', 'pz'], { out: existingTensor });
//   const pastShared = tl.packToSharedAt(tick, ['px', 'py', 'pz'], { out: prevShared });
//   tl.syncToInstancedMeshAt(tick, instNode, { buffer: prevBuf, scale: 0.25 });
//   tl.syncToGaussianSplatAt(tick, splatNode, { buffer: prevBuf, scale: 0.1 });
//   const { added, removed, modified } = tl.diff(t0, t1);
//   // added/removed: [{ loc, values }]; modified: [{ loc, colIdx, oldValue, newValue }]
//   tl.save('saves/run.tl'); const back = bro.table.loadTimeline('saves/run.tl');
//
// ----------------------------------------------------------------------------
// Graphs over Edge Tables
// ----------------------------------------------------------------------------
//   const g = bro.table.createGraph(edges, { srcCol: 'src', dstCol: 'dst', weightCol: 'w',
//                                           directed: true, buildReverse: true });  // CSR index
//   g.nodeCount; g.edgeCount; g.snapshotVersion;
//   g.refresh(edges);                          // rebuilds only if the edge table changed
//   g.degreeOut(id); g.degreeIn(id);
//   g.neighborsOut(id);                        // [{ neighbor, weight, edgeLoc }]
//   g.bfs([root], { maxDepth: 3, reverse: false });       // Table (node_id, depth, parent_id)
//   g.shortestPath(a, b, { weighted: true });  // { found, nodes, edgeLocs, totalWeight }
//   g.connectedComponents({ weak: true });     // Table (node_id, component_id, component_size)
//   g.topologicalSort();                       // { hasCycle, order }
//   g.subgraphEdges(ids, { induced: true });   // edge locations
//   g.dominators(root, { nodes: nodeTbl, nodeIdCol: 'id', selfWeightCol: 'bytes' });
//   // Table (node_id, idom, dom_depth, self_weight, retained_weight)
//
//   bro.profiler.heapSnapshot() gives the JS heap as two of these tables, a
//   node table and an edge table to build a graph over (docs/profiler-api.js).
//
// ----------------------------------------------------------------------------
// Disk Kernel Cache
// ----------------------------------------------------------------------------
//   Compiled query, aggregate, and UDF-fusion native kernels are cached on disk
//   under `<user cache dir>/table-cache/` (capped at 64 MB). Set
//   `BRO_TABLE_CACHE=0` to disable, or `BRO_TABLE_CACHE_DIR=<dir>` to override.

