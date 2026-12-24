/**
 * =============================================================================
 * bro.timeline - Content-Addressed, Forkable Live World & App Engine
 * =============================================================================
 *
 * Combines `brocas` BLAKE3 content-addressed hashing, optional on-disk
 * `bro::cas::Store` persistence (`storePath`), and Merkle DAG deduplication
 * with direct live state capture and restoration across:
 *   - `bro.dynamics` Box3D physics worlds (`trackDynamics`)
 *   - `bro.scene` 3D `SceneGraph` node hierarchies (`trackScene`)
 *   - `bro.table` columnar tables (`trackTable`)
 *   - Live DOM subtrees & form controls (`trackDom`)
 *   - Dynamic entity spawn/destroy/restore lifecycles (`trackEntities`)
 *   - Arbitrary JSON-serializable objects & TypedArrays (`trackState`)
 *
 * Supports instant time-travel rollback, Git-style branches, structural diffs,
 * counterfactual branch exploration (`exploreBranches`), and cryptographically
 * tamper-checked binary delta synchronization (`exportDelta` / `applyDelta`).
 *
 * @example
 *   const tl = bro.timeline.create();
 *   tl.trackDynamics('phys', world, [box])
 *     .trackScene('gfx', scene)
 *     .trackTable('entities', tbl)
 *     .trackState('ui', () => state, (s) => { state = s; });
 *   const h0 = tl.checkpoint('start');
 *   // ... simulate / mutate ...
 *   tl.restore(h0);
 */

/**
 * Content-addressed live world timeline handle created by `bro.timeline.create()`.
 */
class Timeline {
    /**
     * Track a live `bro.dynamics` Box3D world. By default (`opts.fullWorld !== false`),
     * captures both per-body poses/velocities for `bodyIds` (used by `diff()`'s
     * `changedBodies`) and a canonical full Box3D world snapshot (contacts, manifolds,
     * warm-start impulses, broad-phase trees/pairs, constraint graph, islands, sleep
     * state, joints, and geometry), so restoring and stepping again is bit-exact across
     * stacked resting contacts and peers. Pass `{ fullWorld: false }` to capture and
     * restore only the poses, velocities, and wake state of `bodyIds`.
     * @param {string} name
     * @param {Object} world - `bro.dynamics` World handle
     * @param {number[]} bodyIds
     * @param {{fullWorld?: boolean}} [opts]
     * @returns {Timeline}
     */
    trackDynamics(name, world, bodyIds, opts) {}

    /**
     * Track a live `SceneGraph` (all nodes from root if `nodes` is omitted, or specific
     * `SceneNode` handles / names): visibility, TRS transform, Mesh PBR, Light, and Camera data.
     * @param {string} name
     * @param {Object} scene - `SceneGraph` handle
     * @param {Array<Object|string>} [nodes]
     * @returns {Timeline}
     */
    trackScene(name, scene, nodes) {}

    /**
     * Track a live `bro.table` columnar store via canonical `.brotable` binary snapshots.
     * @param {string} name
     * @param {Object} table - `bro.table` instance
     * @returns {Timeline}
     */
    trackTable(name, table) {}

    /**
     * Track arbitrary JSON-serializable state or TypedArray via getter/setter callbacks.
     * @param {string} name
     * @param {() => any} getterFn
     * @param {(val: any) => void} setterFn
     * @returns {Timeline}
     */
    trackState(name, getterFn, setterFn) {}

    /**
     * Track a live DOM subtree: captures and restores `innerHTML`, `style.cssText`,
     * and live form control state (`input`, `textarea`, `select` `.value`,
     * `.checked`, and `.selectedIndex`).
     * @param {string} name
     * @param {Element} rootElement
     * @returns {Timeline}
     */
    trackDom(name, rootElement) {}

    /**
     * Track a dynamic entity registry with automatic spawn/destroy/restore on
     * rollback and `{ spawned, destroyed, modified }` structural diffs.
     * @param {string} name
     * @param {{list: () => Array<string|number>, serialize: (id: string|number) => any, spawn: (id: string|number, state: any) => void, destroy: (id: string|number) => void, restore?: (id: string|number, state: any) => void}} hooks
     * @returns {Timeline}
     */
    trackEntities(name, hooks) {}

    /**
     * Capture all tracked subsystems, BLAKE3-deduplicate blobs, advance the current
     * branch head, and return the 64-character BLAKE3 Merkle commit hash.
     * @param {string} [label]
     * @returns {string}
     */
    checkpoint(label) {}

    /**
     * Restore all tracked subsystems to a commit hash (or unique prefix) or branch name.
     * @param {string} hashOrBranch
     * @returns {{hash: string, branch: string, restoredTracks: number}}
     */
    restore(hashOrBranch) {}

    /**
     * Create or move a named branch pointing at `fromRef` (default current head).
     * @param {string} name
     * @param {string} [fromRef]
     * @returns {string}
     */
    branch(name, fromRef) {}

    /**
     * Switch the active branch to `branchName` and restore its head commit.
     * @param {string} branchName
     * @returns {{branch: string, hash: string, restoredTracks: number}}
     */
    checkout(branchName) {}

    /**
     * Return a map of `{ [branchName]: commitHash }`.
     * @returns {Object<string, string>}
     */
    branches() {}

    /**
     * Return the active branch, commit hash, sequence number, and label.
     * @returns {{branch: string, hash: string, seq: number, label: string}}
     */
    head() {}

    /**
     * Walk first-parent commit history starting from `fromRef` (default head).
     * Merge commits also report `mergeParent`, the commit that was merged in.
     * @param {string} [fromRef]
     * @param {number} [limit=1000]
     * @returns {Array<{hash: string, parent: string, mergeParent?: string, label: string, seq: number, timestampMs: number, trackCount: number}>}
     */
    history(fromRef, limit) {}

    /**
     * Return DAG & BLAKE3 deduplication counters (plus `persistent: true` when
     * backed by an on-disk `bro::cas::Store`).
     * @returns {{commits: number, branches: number, uniqueBlobs: number, totalBlobBytes: number, dedupHits: number, trackCount: number, persistent: boolean}}
     */
    stats() {}

    /**
     * Compute a structural diff between two commits or branches, including per-body
     * pose/velocity deltas for `dynamics`, per-node property lists for `scene`,
     * and `spawned`/`destroyed`/`modified` IDs for `entities`.
     *
     * A `dynamics` track with a full world snapshot also has `changedRecords`: the name of
     * everything in the world that differs, however little, such as `body 3 sim.center`,
     * `contact 14 manifold 0 point 2.normalImpulse` or `contact 15.setIndex (only in b)`. So
     * two frames whose hashes differ say where, when `changedBodies` is empty. The first 64
     * are listed and `changedRecordCount` is how many there are. Bodies are named by their
     * `bodyId`; contacts, shapes and joints by Box3D's own index. `changedRecords` is null
     * when they could not be listed.
     *
     * With `other`, `refB` is that timeline's: what differs between two peers in this process.
     * (A remote peer's frame comes over with `exportDelta` / `applyDelta`.)
     * @example
     *   const bad = rbA.bisectDesync((f) => rbB.frameHash(f)).firstBadFrame;
     *   tlA.diff(rbA.frameHash(bad), rbB.frameHash(bad), tlB).tracks.phys.changedRecords;
     * @param {string} refA
     * @param {string} refB
     * @param {Timeline} [other]
     * @returns {{hashA: string, hashB: string, identical: boolean, tracks: Object<string, {kind: string, changed: boolean, hashA: string, hashB: string, changedBodies?: Array<{bodyId: number, posDist: number, velDist: number, rotDiff: number}>, changedRecords?: string[]|null,changedRecordCount?: number, changedNodes?: Array<{id: number, name: string, changedProps: string[]}>, spawned?: string[], destroyed?: string[], modified?: string[], bytesA?: number, bytesB?: number}>}}
     */
    diff(refA, refB, other) {}

    /**
     * Counterfactual branch exploration: for each `{ name, run }` candidate, restores
     * `fromRef`, executes `run(timeline)` on a branch named after the candidate,
     * checkpoints the outcome, and ranks results by returned numeric score (or
     * `{ score, meta? }`). On exit the caller's branch is active again with the live
     * state at `fromRef`, unless `commitBest: true` leaves the best candidate's branch
     * and state active.
     *
     * Every candidate is checked before anything runs: a duplicate name, or a name
     * that is an existing branch whose tip is not `fromRef`, throws without changing
     * the timeline. When a `run` throws, returns a value that is not a score, or its
     * checkpoint fails, the caller's branch and the `fromRef` state are restored and
     * the error is rethrown; the branches made so far stay (the failing candidate's
     * points at `fromRef` unless its `run` checkpointed).
     * @param {string} fromRef
     * @param {Array<{name: string, run: (tl: Timeline) => number|{score: number, meta?: any}}>} candidates
     * @param {{minimize?: boolean, commitBest?: boolean}} [opts]
     * @returns {{fromHash: string, best: {name: string, branch: string, hash: string, score: number, meta?: any}|null, results: Array<{name: string, branch: string, hash: string, score: number, meta?: any}>}}
     */
    exploreBranches(fromRef, candidates, opts) {}

    /**
     * Restore `fromRef`, create/switch to `branchName`, run an optimization or
     * closed-loop MPC rollout `runFn(timeline)`, and checkpoint the resulting state
     * onto `branchName` (label `opts.label`, default `optimize:<branchName>`). If
     * `runFn` throws or the checkpoint fails, the caller's branch and the `fromRef`
     * state are restored and the error is rethrown. Pass `{ commit: false }` to leave
     * the checkpoint on `branchName` while restoring the caller's original branch and
     * state at `fromRef`. Throws without changing the timeline when `branchName` is an
     * existing branch whose tip is not `fromRef`.
     * @param {string} fromRef
     * @param {string} branchName
     * @param {(tl: Timeline) => any} runFn
     * @param {{commit?: boolean, label?: string}} [opts]
     * @returns {{branch: string, fromHash: string, hash: string, committed: boolean, result: any}}
     */
    optimizeBranch(fromRef, branchName, runFn, opts) {}

    /**
     * 3-way Merkle DAG merge of `otherRef` into the current branch. The base is the
     * lowest common ancestor over both parents of every merge commit (on a
     * criss-cross, the candidate with the highest `seq`). Returns `upToDate: true`
     * when `theirs` is already an ancestor of the head, and fast-forwards (moving the
     * branch, no new commit) when the head is an ancestor of `theirs`. Otherwise
     * tracks changed on one side only are taken from that side, and tracks changed
     * differently on both go to `opts.resolver(trackName, { track, baseHash, oursHash,
     * theirsHash })` (called with the timeline as `this`; return `'ours'`, `'theirs'`
     * or anything else for a conflict) or, without a resolver, `opts.strategy`
     * (`'fail'` default, `'ours'`, `'theirs'`). Any remaining conflict returns
     * `merged: false` with `oursHash`/`theirsHash` and leaves the timeline unchanged.
     * Otherwise a merge commit (label `opts.label`, default `merge:<otherRef>`) is
     * made with the head as `parent` and `theirs` as `mergeParent`, so a later merge
     * of the same branch uses it as the base, and the live subsystems are restored to
     * it. Throws when the timeline has no head commit or `otherRef` is unknown.
     * @param {string} otherRef
     * @param {{strategy?: 'fail'|'ours'|'theirs', label?: string, resolver?: (track: string, info: {track: string, baseHash: string, oursHash: string, theirsHash: string}) => 'ours'|'theirs'|'fail'}} [opts]
     * @returns {{merged: boolean, fastForward: boolean, upToDate?: boolean, hash?: string, baseHash: string, oursHash?: string, theirsHash?: string, conflicts: string[], takenFromTheirs?: string[], restoredTracks?: number}}
     */
    merge(otherRef, opts) {}

    /**
     * Return the sorted list of all BLAKE3 commit hashes and in-memory blob hashes
     * in this timeline, suitable for passing directly as `exportDelta({ knownHashes })`
     * to compute minimal incremental sync deltas. (With `storePath`, blobs still only
     * on disk are not listed until something reads them.)
     * @returns {string[]}
     */
    knownHashes() {}

    /**
     * Serialize commits and blobs into a self-contained binary delta packet (`BTL1`).
     * Commits are collected from `target` (a branch, hash or prefix; default the head)
     * and, unless `includeBranches: false`, from every branch tip, following both
     * `parent` and `mergeParent` and stopping at any commit in `knownHashes`; blobs
     * in `knownHashes` are left out. The packet also carries the branch map (when
     * `includeBranches`) and the target hash. Throws on an unknown `target`.
     * @param {{knownHashes?: string[], target?: string, includeBranches?: boolean}} [opts]
     * @returns {Uint8Array}
     */
    exportDelta(opts) {}

    /**
     * Verify every incoming blob BLAKE3 digest and Merkle commit hash in a binary delta
     * packet (`BTL1`) before atomically merging it into this timeline. Throws on any
     * hash mismatch or truncation, and when the timeline would not then hold every
     * commit's parents (`parent` and `mergeParent`), every manifest entry's blob, every
     * branch tip and the target (a delta made against `knownHashes` this timeline
     * lacks), without modifying destination state.
     *
     * Branch pointers only fast-forward. A branch this timeline lacks is created. An
     * incoming tip replaces the local one when the local tip is empty or an ancestor
     * of it, and an empty or equal incoming tip changes nothing. Any other incoming
     * tip (one behind the local tip, or diverged from it) leaves the local tip and
     * its branch name is listed in `branchesKept`. The packet's target is
     * treated as an incoming tip for the current branch, and the head moves to it
     * when the head is empty or an ancestor of it. Moving the head does not restore
     * the live subsystems; call `restore` for that. `branchesUpdated` counts branch
     * pointers that changed.
     * @param {Uint8Array} bytes
     * @returns {{headHash: string, blobsAdded: number, commitsAdded: number, branchesUpdated: number, branchesKept: string[]}}
     */
    applyDelta(bytes) {}

    /**
     * Create a content-addressed deterministic multiplayer rollback session backed
     * by this timeline's BLAKE3 Merkle DAG. Unchanged subsystem tracks deduplicate
     * automatically across rollback frames, mispredicted remote inputs trigger
     * instant `restore` + resimulation, `bisectDesync` pinpoints the exact first
     * divergent frame in $O(\log N)$ hash probes (combining directly with
     * `timeline.diff()` for structural per-body/node/entity diagnostics), and
     * `exportJoinDelta` / `applyJoinDelta` stream tamper-checked mid-match join deltas.
     *
     * `tickFn(inputs, frame)` advances the tracked subsystems by one frame; each frame
     * is checkpointed with label `frame:<n>` and `seq` = frame number. If the timeline
     * has no head yet, a `frame:0` checkpoint is made; the head becomes frame 0.
     * `playerCount` is clamped to 1-16 (default 2), `localPlayerId` to the player
     * range (default 0), `maxRollbackFrames` to 4-2048 (default 128).
     *
     * @param {(inputs: number[], frame: number) => void} tickFn
     * @param {{playerCount?: number, localPlayerId?: number, maxRollbackFrames?: number}} [opts]
     * @returns {TimelineRollbackSession}
     */
    createRollbackSession(tickFn, opts) {}

    /**
     * Create a networked rollback multiplayer session wrapping
     * `createRollbackSession(tickFn, opts)` with a binary wire protocol (`BTR1`)
     * over `bro.net` (UDP) or a custom `{ send(peerId, bytes, opts) }`
     * transport. Handles redundant sliding-window input bundles, RTT-adaptive
     * input delay (`inputDelayMin`..`inputDelayMax`), rolling confirmed BLAKE3
     * frame-hash verification, automatic authoritative resync on persistent
     * desync (`autoResync`), and sliding-window chunked late-join / resync
     * snapshot streaming with `SNAP_ACK` selective retransmission and BLAKE3
     * integrity checks before applying any snapshot.
     *
     * When neither `opts.transport` nor `opts.net` is given and `bro.net` is
     * available (and `attachNet !== false`), the session automatically registers
     * packet listeners on `bro.net` (remember to call `close()` when done).
     *
     * @param {(inputs: number[], frame: number) => void} tickFn
     * @param {{
     *   playerCount?: number,
     *   localPlayerId?: number,
     *   maxRollbackFrames?: number,
     *   isHost?: boolean,
     *   authority?: boolean,
     *   authorityPeerId?: number,
     *   redundancy?: number,
     *   inputDelay?: number,
     *   inputDelayMin?: number,
     *   inputDelayMax?: number,
     *   adaptiveDelay?: boolean,
     *   delayAdaptInterval?: number,
     *   tickHz?: number,
     *   hashInterval?: number,
     *   chunkSize?: number,
     *   windowSize?: number,
     *   reliableChunks?: boolean,
     *   retransmitMs?: number,
     *   autoResync?: boolean,
     *   inputChannel?: number,
     *   controlChannel?: number,
     *   net?: Object,
     *   attachNet?: boolean,
     *   transport?: {send: (peerId: number, bytes: Uint8Array, opts?: {reliable?: boolean, channel?: number}) => void},
     *   onDesync?: (info: {frame: number, peerId: number, localHash: string, peerHash: string}) => void,
     *   onJoinComplete?: (info: {transferId: number, peerId: number, currentFrame: number, headHash: string, bytes: number, resync: boolean}) => void,
     *   onResync?: (info: {transferId: number, peerId: number, currentFrame: number, headHash: string, bytes: number, resync: boolean}) => void,
     * }} [opts]
     * @returns {TimelineNetRollbackSession}
     */
    createNetRollbackSession(tickFn, opts) {}
}

/**
 * Content-addressed rollback networking session returned by
 * `timeline.createRollbackSession(tickFn, opts)`. The class has no global or
 * `bro.timeline` constructor; sessions come only from `createRollbackSession`.
 *
 * Frames start at 1 (frame 0 is the session's initial commit). A player whose input
 * for a frame has not arrived is predicted with that player's last confirmed input.
 * The session keeps the last `maxRollbackFrames + 2` frames.
 */
class TimelineRollbackSession {
    /** @readonly @type {Timeline} backing content-addressed timeline */
    timeline;

    /**
     * Simulate the next frame and checkpoint it. `localInput` as a number confirms
     * `localPlayerId`'s input; as an array, each numeric element confirms that
     * player's input. Inputs buffered by `receiveRemoteInput` for this frame are used.
     * `checksumLow32` is the first 8 hex digits of `hash` as an unsigned integer.
     * @param {number|number[]} [localInput]
     * @returns {{frame: number, hash: string, checksumLow32: number, inputs: number[]}}
     */
    advanceFrame(localInput) {}

    /**
     * Deliver a remote player's input for `frame`. A frame not yet simulated buffers
     * it. Otherwise, if it differs from the input the frame was simulated with, the
     * state rolls back to `frame - 1` and frames `frame..currentFrame` resimulate
     * (later frames that had predicted this player take the new input).
     *
     * `peerHash` is the sender's commit hash for `frame`, which the sender must have
     * computed with every input of frames 1..`frame` confirmed. It is stored and
     * compared once this session has confirmed inputs for every player on frames
     * 1..`frame` (after any resimulation); every hash reported for the frame is
     * compared, and a mismatch sets the sticky
     * `desyncDetected`. Throws `RangeError`, without changing the session, when
     * `playerId` is out of range, `frame` is 0 or no longer in the window, or the
     * frame before it was evicted.
     * @param {number} frame
     * @param {number} playerId
     * @param {number} input
     * @param {string} [peerHash]
     * @returns {{rolledBack: boolean, framesResimulated: number, currentFrame: number, currentHash: string, desyncDetected: boolean}}
     */
    receiveRemoteInput(frame, playerId, input, peerHash) {}

    /**
     * Return the BLAKE3 commit hash recorded at `frame` (default `currentFrame`;
     * frame 0 is the initial commit), or `null` when the frame is not in the window.
     * @param {number} [frame]
     * @returns {string|null}
     */
    frameHash(frame) {}

    /**
     * Binary-search frame 0 and the window's simulated frames to find the earliest
     * frame whose hash differs from the peer's, asking `peerHashes(frame)` (or reading
     * `peerHashes[frame]` from an object) in $O(\log N)$ queries. Sets
     * `desyncDetected` when one is found. With no divergence, `firstBadFrame` is -1
     * and `lastGoodFrame` the last frame; with frame 0 already divergent,
     * `lastGoodFrame` is -1.
     * @param {((frame: number) => string|null)|Object<string, string>} peerHashes
     * @returns {{desynced: boolean, firstBadFrame: number, lastGoodFrame: number, queriesUsed: number, localHash: string, peerHash: string}}
     */
    bisectDesync(peerHashes) {}

    /**
     * Export a mid-match late-join packet: `delta` is
     * `timeline.exportDelta({ knownHashes, includeBranches: true })`, and `frames`
     * lists the window's frame records with which players' inputs are confirmed.
     * @param {string[]} [knownHashes]
     * @returns {{currentFrame: number, initialHash: string, playerCount: number, delta: Uint8Array, frames: Array<{frame: number, hash: string, inputs: number[], confirmed: boolean[]}>}}
     */
    exportJoinDelta(knownHashes) {}

    /**
     * Apply a late-join packet from `exportJoinDelta(...)`: `timeline.applyDelta`
     * the delta, restore the live subsystems to the packet's `currentFrame` commit,
     * point the current branch at it, and replace the frame window with the packet's
     * frames (a frame without `confirmed` counts as confirmed for every player).
     * Throws before changing anything when `playerCount` differs from this
     * session's, `currentFrame`, `initialHash` or a frame record is missing or
     * malformed, or `applyDelta` refuses the delta. Throws after the delta is applied
     * if the `currentFrame` commit cannot be restored.
     * @param {{currentFrame: number, initialHash: string, playerCount: number, delta: Uint8Array, frames: Array<{frame: number, hash: string, inputs: number[], confirmed?: boolean[]}>}} packet
     * @returns {{currentFrame: number, headHash: string, restoredTracks: number, deltaInfo: {headHash: string, blobsAdded: number, commitsAdded: number, branchesUpdated: number, branchesKept: string[]}}}
     */
    applyJoinDelta(packet) {}

    /**
     * Call `timeline.merge(otherRef, opts)` (e.g. a remote UI/HUD or inventory
     * branch) and record the resulting head as the current frame's hash. Returns
     * `merge`'s result.
     * @param {string} otherRef
     * @param {{strategy?: 'fail'|'ours'|'theirs', label?: string, resolver?: (track: string, info: {track: string, baseHash: string, oursHash: string, theirsHash: string}) => 'ours'|'theirs'|'fail'}} [opts]
     * @returns {{merged: boolean, fastForward: boolean, upToDate?: boolean, hash?: string, baseHash: string, oursHash?: string, theirsHash?: string, conflicts: string[], takenFromTheirs?: string[], restoredTracks?: number}}
     */
    reconcileBranch(otherRef, opts) {}

    /**
     * Rollback counters and CAS deduplication statistics. `confirmedThrough` is the last
     * frame whose hash is final (every frame up to it confirmed for every player);
     * `hashCheckStalled` is true once a frame left the window before it was confirmed,
     * after which peer hashes for later frames are never compared (until a join resets it).
     * @returns {{currentFrame: number, rollbackCount: number, totalFramesResimulated: number, desyncDetected: boolean, bufferedFrames: number, confirmedThrough: number, hashCheckStalled: boolean, dedupHits: number, uniqueBlobs: number}}
     */
    stats() {}
}

/**
 * Networked rollback multiplayer session returned by
 * `timeline.createNetRollbackSession(tickFn, opts)`. The class has no global or
 * `bro.timeline` constructor; sessions come only from `createNetRollbackSession`.
 */
class TimelineNetRollbackSession {
    /** @readonly @type {Timeline} backing content-addressed timeline */
    timeline;

    /** @readonly @type {TimelineRollbackSession} underlying rollback session */
    rollback;

    /**
     * Register a remote peer (`peerId` from `bro.net` or custom transport) and
     * map it to `playerId` (or `-1` for a spectator / observer).
     * @param {number} peerId
     * @param {number} [playerId=-1]
     */
    addPeer(peerId, playerId) {}

    /**
     * Unregister `peerId` and drop any in-flight snapshot transfers for it.
     * @param {number} peerId
     */
    removePeer(peerId) {}

    /**
     * Advance one local simulation frame with `localInput` (applying the current
     * `inputDelay` queue), broadcast a redundant input bundle (plus periodic
     * confirmed BLAKE3 frame hashes) to all registered peers, and drive pending
     * snapshot retransmissions / RTT-adaptive delay updates.
     * @param {number} [localInput=0]
     * @returns {{frame: number, scheduledFrame: number, inputDelay: number, hash: string, inputs: number[]}}
     */
    step(localInput) {}

    /**
     * Feed an incoming wire packet (`Uint8Array`) from `peerId` into the session
     * (called automatically when attached to `bro.net`, or directly when using a
     * custom `transport`). Returns `true` if the packet carried the `BTR1` magic
     * header and was handled.
     * @param {number} peerId
     * @param {Uint8Array} bytes
     * @returns {boolean}
     */
    handlePacket(peerId, bytes) {}

    /**
     * Drive chunked snapshot retransmissions, sliding-window sends, and periodic
     * ping/RTT maintenance without advancing a simulation frame. `step()` does it too:
     * a side that has stopped stepping while others still wait for its inputs keeps
     * calling this every frame, as it is what repeats the last inputs if they were lost.
     * @returns {{retransmittedChunks: number, activeOutboundTransfers: number, activeInboundTransfers: number}}
     */
    poll() {}

    /**
     * Request a mid-match chunked late-join snapshot from `peerId` (defaults to
     * `authorityPeerId` or first registered peer).
     * @param {number} [peerId]
     * @returns {boolean}
     */
    requestJoin(peerId) {}

    /**
     * Request an authoritative chunked resync snapshot from `peerId` (defaults
     * to `authorityPeerId` or first registered peer).
     * @param {number} [peerId]
     * @returns {boolean}
     */
    requestResync(peerId) {}

    /**
     * Proactively export and stream a chunked join/resync snapshot to `peerId`,
     * optionally filtering out already-known BLAKE3 hashes (`knownHashes` array
     * or `{ knownHashes?: string[] }`). Returns the numeric `transferId` (`0` if
     * export failed or exceeded the 65,535-chunk limit).
     * @param {number} peerId
     * @param {string[]|{knownHashes?: string[]}} [knownHashesOrOpts]
     * @returns {number}
     */
    sendSnapshot(peerId, knownHashesOrOpts) {}

    /**
     * Detach `bro.net` listeners (if attached) and clear active transfers.
     */
    close() {}

    /**
     * Combined rollback, RTT/input-delay, wire packet, chunked snapshot, and
     * desync/resync telemetry counters.
     * @returns {{
     *   currentFrame: number,
     *   confirmedThrough: number,
     *   rollbackCount: number,
     *   totalFramesResimulated: number,
     *   desyncDetected: boolean,
     *   bufferedFrames: number,
     *   dedupHits: number,
     *   uniqueBlobs: number,
     *   inputDelay: number,
     *   smoothedRttMs: number,
     *   packetsSent: number,
     *   packetsRecv: number,
     *   inputBundlesSent: number,
     *   inputBundlesRecv: number,
     *   chunksSent: number,
     *   chunksRecv: number,
     *   chunksRetransmitted: number,
     *   snapshotsCompleted: number,
     *   snapshotsRejected: number,
     *   desyncCount: number,
     *   resyncCount: number,
     *   peerCount: number,
     * }}
     */
    stats() {}
}

/** True when `bro.timeline` is available. */
bro.timeline.available = true;

/** `Timeline` constructor handle (throws when called; use `bro.timeline.create()`). */
bro.timeline.Timeline = Timeline;

/**
 * Create a new content-addressed live world timeline, optionally backed by an
 * on-disk `bro::cas::Store` directory (`storePath`) that automatically persists
 * and reloads commits, branches, and BLAKE3 blobs across sessions.
 * @param {{storePath?: string, verifyOnRead?: boolean}} [opts]
 * @returns {Timeline}
 */
bro.timeline.create = function(opts) {};
