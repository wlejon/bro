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
     * Play a game together with other computers: each runs all of it, and a `Match` decides
     * which frames run with whose inputs. `tick(inputs, frame)` advances the tracked
     * subsystems by one frame, `inputs[p]` being player p's int32 (0 is nothing pressed);
     * everything it reads and changes has to be tracked, and the same everywhere at frame 0.
     * Frames start at 1. Tracks added after this are not part of the match. Its frames are
     * kept apart from the timeline's commits.
     *
     * One player is the host (`me: 0`, unless `host` says otherwise): the others connect to
     * that computer and to no other. It settles what everybody's input was in every frame.
     * Until an input is settled a guess stands in for it (the last one, for `hold` frames,
     * then 0), and when it was wrong the game goes back and runs again. What holds:
     *
     * - with everybody's inputs in, all players are in exactly the same state
     * - an input is repeated until it is known to have come; it counts if it comes within
     *   `settle` frames, and after that the guess everybody played with stands
     * - a player who is away, or whose connection is, holds up nobody else. When they are
     *   back they catch up by themselves. Without its host a game runs on for `window`
     *   frames and then waits for it
     * - who joins late, was away long, or whose game has come to differ from the host's is
     *   sent the host's state
     * - damaged, repeated and overtaken packets do no harm
     *
     * Without a `transport` it plays over `bro.net`: host or connect first or later, as you
     * like. A transport has `send(peer, bytes, { reliable, channel })`; hand what arrives to
     * `receive`, and tell of connections with `addPeer` / `removePeer`. A `reliable` message
     * has to arrive once and whole, of any size; the others may be lost.
     *
     * @param {(inputs: number[], frame: number) => void} tick
     * @param {{
     *   players?: number, me?: number, host?: boolean, fps?: number,
     *   window?: number, settle?: number, hold?: number,
     *   delayMin?: number, delayMax?: number, catchUp?: number, hashEvery?: number,
     *   net?: Object, transport?: {send: (peer: number, bytes: Uint8Array, opts: {reliable: boolean, channel: number}) => void},
     *   ondiverged?: (e: {frame: number, peer: number}) => void,
     *   onrestored?: (e: {frame: number, peer: number}) => void,
     * }} [opts] - `players` 1-16 (2); `me` (0); `fps` how often `step` is called (60);
     *   `settle` (64) and `window` (128, at least twice `settle`) in frames; `hold` (30);
     *   `delayMin` (0) and `delayMax` (6) frames between an input and its effect, chosen
     *   by how slow the network is; `catchUp` (8) the most frames one `step` runs;
     *   `hashEvery` (15) which settled frames are compared with the host's.
     *   `ondiverged` is called on both sides, `onrestored` on the one that was sent the state.
     * @returns {Match}
     */
    createMatch(tick, opts) {}
}

/** A game played together, from `timeline.createMatch(tick, opts)`. */
class Match {
    /** @readonly @type {Timeline} */
    timeline;

    /**
     * Call once per frame of the game with what this player is pressing. Runs one frame;
     * more when catching up; none when ahead of the host, cut off from it, or not yet in
     * the match. When `tick` throws, the frame is undone, the error comes out of here (or
     * out of `poll`), and the next call tries again.
     * @param {number} [input=0]
     * @param {number} [nowMs] - The time, for a run that is not in real time
     * @returns {number} Frames run
     */
    step(input, nowMs) {}

    /**
     * Take in what has arrived and repeat what may be lost, without running a frame. Call
     * it every frame while the game is not stepping: others may still wait for the last inputs.
     * @param {number} [nowMs]
     */
    poll(nowMs) {}

    /**
     * Hand over a packet (own transport only). False when it is damaged or not a match's.
     * @param {number} peer
     * @param {Uint8Array} bytes
     * @param {number} [nowMs]
     * @returns {boolean}
     */
    receive(peer, bytes, nowMs) {}

    /**
     * A connection is there (own transport only). The host adds every other player's, the
     * others the host's. Of two for one player the later counts.
     * @param {number} peer
     */
    addPeer(peer) {}

    /** @param {number} peer */
    removePeer(peer) {}

    /**
     * The hash of the state at a settled frame that is a multiple of `hashEvery`, or null
     * when it is not settled yet or long past. The same for every player.
     * @param {number} frame
     * @returns {string|null}
     */
    hashAt(frame) {}

    /**
     * Everybody's inputs in `frame`: settled, or the guess so far. Null once forgotten; the
     * host remembers 3600 frames.
     * @param {number} frame
     * @returns {number[]|null}
     */
    inputsAt(frame) {}

    /**
     * `frame` is the last one run and `settled` the last that is final. `restoring`: the
     * host's state has been asked for. `waiting`: the last step ran nothing. `refused`
     * counts packets that made no sense.
     * @returns {{frame: number, settled: number, delay: number, rttMs: number, waiting: boolean, restoring: boolean, rollbacks: number, framesRerun: number, diverged: number, restored: number, refused: number, keptFrames: number}}
     */
    stats() {}

    /** Leave the match and stop listening to `bro.net`; its connections stay. */
    close() {}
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
