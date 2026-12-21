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
     * Track a live `bro.dynamics` Box3D world's body poses, velocities, and sleep states.
     * @param {string} name
     * @param {Object} world - `bro.dynamics` World handle
     * @param {number[]} bodyIds
     * @returns {Timeline}
     */
    trackDynamics(name, world, bodyIds) {}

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
     * Walk parent commit history starting from `fromRef` (default head).
     * @param {string} [fromRef]
     * @param {number} [limit=1000]
     * @returns {Array<{hash: string, parent: string, label: string, seq: number, timestampMs: number, trackCount: number}>}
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
     * @param {string} refA
     * @param {string} refB
     * @returns {{hashA: string, hashB: string, identical: boolean, tracks: Object<string, {kind: string, changed: boolean, hashA: string, hashB: string, changedBodies?: Array<{bodyId: number, posDist: number, velDist: number, rotDiff: number}>, changedNodes?: Array<{id: number, name: string, changedProps: string[]}>, spawned?: string[], destroyed?: string[], modified?: string[], bytesA?: number, bytesB?: number}>}}
     */
    diff(refA, refB) {}

    /**
     * Counterfactual branch exploration: for each `{ name, run }` candidate, restores
     * `fromRef`, executes `run(timeline)` on a dedicated branch, checkpoints the outcome,
     * and ranks results by returned numeric score (or `{ score, meta? }`). Restores
     * `fromRef` on exit unless `commitBest: true`.
     * @param {string} fromRef
     * @param {Array<{name: string, run: (tl: Timeline) => number|{score: number, meta?: any}}>} candidates
     * @param {{minimize?: boolean, commitBest?: boolean}} [opts]
     * @returns {{fromHash: string, best: {name: string, branch: string, hash: string, score: number, meta?: any}|null, results: Array<{name: string, branch: string, hash: string, score: number, meta?: any}>}}
     */
    exploreBranches(fromRef, candidates, opts) {}

    /**
     * Restore `fromRef`, create/switch to `branchName`, run an optimization or
     * closed-loop MPC rollout `runFn(timeline)` (safely rolling back to `fromRef`
     * if `runFn` throws), and checkpoint the resulting state onto `branchName`.
     * Pass `{ commit: false }` to leave the checkpoint on `branchName` while
     * restoring the caller's original branch and state at `fromRef`.
     * @param {string} fromRef
     * @param {string} branchName
     * @param {(tl: Timeline) => any} runFn
     * @param {{commit?: boolean, label?: string}} [opts]
     * @returns {{branch: string, fromHash: string, hash: string, committed: boolean, result: any}}
     */
    optimizeBranch(fromRef, branchName, runFn, opts) {}

    /**
     * 3-way Merkle DAG merge of `otherRef` into the current branch using the
     * lowest common ancestor (LCA). Fast-forwards when `ours` is an ancestor of
     * `theirs`, auto-merges disjoint track edits without conflict, and handles
     * true per-track conflicts via `opts.strategy` (`'fail' | 'ours' | 'theirs'`)
     * or a custom `opts.resolver(trackName, { track, baseHash, oursHash, theirsHash })`.
     * Restores the live subsystems to the merged commit on success.
     * @param {string} otherRef
     * @param {{strategy?: 'fail'|'ours'|'theirs', label?: string, resolver?: (track: string, info: {track: string, baseHash: string, oursHash: string, theirsHash: string}) => 'ours'|'theirs'|'fail'}} [opts]
     * @returns {{merged: boolean, fastForward: boolean, upToDate?: boolean, hash?: string, baseHash: string, oursHash?: string, theirsHash?: string, conflicts: string[], takenFromTheirs?: string[], restoredTracks?: number}}
     */
    merge(otherRef, opts) {}

    /**
     * Return the sorted list of all BLAKE3 commit and blob hashes currently
     * resident in this timeline, suitable for passing directly as
     * `exportDelta({ knownHashes })` to compute minimal incremental sync deltas.
     * @returns {string[]}
     */
    knownHashes() {}

    /**
     * Serialize reachable commits and blobs (excluding any in `knownHashes`) into a
     * self-contained binary delta packet (`BTL1`).
     * @param {{knownHashes?: string[], target?: string, includeBranches?: boolean}} [opts]
     * @returns {Uint8Array}
     */
    exportDelta(opts) {}

    /**
     * Verify every incoming blob BLAKE3 digest and Merkle commit hash in a binary delta
     * packet (`BTL1`) before atomically merging it into this timeline. Throws on any
     * hash mismatch or truncation, and when the timeline would not then hold every
     * commit's parent, every manifest entry's blob, every branch tip and the target
     * (a delta made against `knownHashes` this timeline lacks), without modifying
     * destination state.
     * @param {Uint8Array} bytes
     * @returns {{headHash: string, blobsAdded: number, commitsAdded: number, branchesUpdated: number}}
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
     * @param {(inputs: number[], frame: number) => void} tickFn
     * @param {{playerCount?: number, localPlayerId?: number, maxRollbackFrames?: number}} [opts]
     * @returns {TimelineRollbackSession}
     */
    createRollbackSession(tickFn, opts) {}
}

/**
 * Content-addressed rollback networking session returned by
 * `timeline.createRollbackSession(tickFn, opts)`.
 */
class TimelineRollbackSession {
    /** @readonly @type {Timeline} backing content-addressed timeline */
    timeline;

    /**
     * Advance the simulation by one frame using `localInput` (number for `localPlayerId`,
     * or array of inputs for all players), checkpointing all tracked subsystems into the
     * BLAKE3 timeline.
     * @param {number|number[]} [localInput]
     * @returns {{frame: number, hash: string, hash32: number, inputs: number[]}}
     */
    advanceFrame(localInput) {}

    /**
     * Deliver a confirmed remote input for `(frame, playerId)`. If it differs from the
     * predicted input used when `frame` was simulated, automatically rolls the timeline
     * back to `frame - 1` and resimulates through `currentFrame`. Optionally compares
     * `remoteHash` against the post-resimulation frame hash to flag desyncs.
     * @param {number} frame
     * @param {number} playerId
     * @param {number} input
     * @param {string} [remoteHash]
     * @returns {{rolledBack: boolean, fromFrame: number, resimulatedFrames: number, currentFrame: number, headHash: string, desync: boolean}}
     */
    receiveRemoteInput(frame, playerId, input, remoteHash) {}

    /** Return the 64-character BLAKE3 Merkle commit hash recorded at `frame` (or `null` if evicted/unsimulated). @param {number} frame @returns {string|null} */
    frameHash(frame) {}

    /**
     * Binary-search the rollback window in $O(\log N)$ calls to `peerHashFn(frame)`
     * to pinpoint the exact earliest divergent frame (`firstBadFrame`) and its
     * preceding matching frame (`lastGoodFrame`).
     * @param {(frame: number) => string|null} peerHashFn
     * @returns {{desynced: boolean, firstBadFrame: number, lastGoodFrame: number, queriesUsed: number, localHash: string, peerHash: string}}
     */
    bisectDesync(peerHashFn) {}

    /**
     * Export a tamper-checked incremental mid-match late-join packet containing the
     * minimal `BTL1` BLAKE3 delta (omitting `knownHashes`) plus rollback frame metadata.
     * @param {string[]} [knownHashes]
     * @returns {{currentFrame: number, headHash: string, lastConfirmedInput: number[], delta: Uint8Array}}
     */
    exportJoinDelta(knownHashes) {}

    /**
     * Verify and atomically apply a late-join packet from `exportJoinDelta(...)`,
     * restoring all live subsystems to the host's `currentFrame` so the joining peer
     * continues in bit-exact lockstep.
     * @param {{currentFrame: number, headHash: string, lastConfirmedInput?: number[], delta: Uint8Array}} packet
     * @returns {{currentFrame: number, headHash: string, restoredTracks: number, blobsAdded: number, commitsAdded: number}}
     */
    applyJoinDelta(packet) {}

    /**
     * 3-way Merkle DAG reconciliation merging non-conflicting tracks from `otherRef`
     * (e.g. a remote UI/HUD or inventory branch) onto the live rollback head.
     * @param {string} otherRef
     * @param {{strategy?: 'fail'|'ours'|'theirs', label?: string}} [opts]
     * @returns {{merged: boolean, fastForward: boolean, hash?: string, baseHash: string, conflicts: string[], takenFromTheirs?: string[], restoredTracks?: number}}
     */
    reconcileBranch(otherRef, opts) {}

    /** Return rollback counters and BLAKE3 CAS deduplication statistics. @returns {{currentFrame: number, rollbackCount: number, totalFramesResimulated: number, desyncDetected: boolean, bufferedFrames: number, dedupHits: number, uniqueBlobs: number}} */
    stats() {}
}

/** True when `bro.timeline` is available. */
bro.timeline.available = true;

/** `Timeline` constructor handle. */
bro.timeline.Timeline = Timeline;

/** `TimelineRollbackSession` constructor handle. */
bro.timeline.TimelineRollbackSession = TimelineRollbackSession;

/**
 * Create a new content-addressed live world timeline, optionally backed by an
 * on-disk `bro::cas::Store` directory (`storePath`) that automatically persists
 * and reloads commits, branches, and BLAKE3 blobs across sessions.
 * @param {{storePath?: string, verifyOnRead?: boolean}} [opts]
 * @returns {Timeline}
 */
bro.timeline.create = function(opts) {};
