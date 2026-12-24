// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * =============================================================================
 * bro.net & bro.net.sync - Game Networking and Replication System
 * =============================================================================
 *
 * Low-level UDP networking for games, voice and other live data: raw binary
 * packets, structured clone messaging, and eight channels that do not hold
 * each other up. Reliable messages arrive whole and in order within their
 * channel; unreliable ones arrive whole or not at all, and never twice. The
 * sending rate follows the bandwidth it measures, so a file on one channel
 * leaves the latency of a voice on another alone.
 *
 * Every connection is encrypted with keys of its own: nobody on the way can
 * read, change or add anything. They do not say who the peer is; an app that
 * must know checks that itself.
 *
 * One message holds up to 16 MB when reliable, 1 MB when not.
 * * Includes bro.net.sync high-level multiplayer state replication and RPCs.
 * @typedef {Object} NetStats
 * @property {number} [ping] - Round trip, in milliseconds
 * @property {number} [packetLoss] - 0..1, of what this side sent lately
 * @property {number} [bytesSent] - Per second
 * @property {number} [bytesRecv] - Per second
 */

/**
 * @typedef {Object} NetSendOptions
 * @property {boolean} [reliable=true]
 * @property {number} [channel=0] - 0..7
 * @property {boolean} [nodelay=false] - Send at once instead of waiting up to a
 *   millisecond for more to share the packet. An unreliable one also goes ahead of
 *   everything else, and is dropped when the network is full: for voice and input.
 */

// ── Namespaces ───────────────────────────────────────────────────────────────

/**
 * @type {EventHandler}
 */
bro.net.onconnect;

/**
 * @type {EventHandler}
 */
bro.net.onConnect;

/**
 * @type {EventHandler}
 */
bro.net.ondisconnect;

/**
 * @type {EventHandler}
 */
bro.net.onDisconnect;

/**
 * @type {EventHandler}
 */
bro.net.onmessage;

/**
 * @type {EventHandler}
 */
bro.net.onMessage;

/**
 * Start the networking subsystem explicitly (host and connect start it too).
 * @returns {boolean}
 */
bro.net.init = function() {};

/**
 * Shut down all connections, stop hosting, and close the networking subsystem.
 */
bro.net.close = function() {};

/**
 * @param {'connect'|'disconnect'|'message'} type
 * @param {Function} listener
 */
bro.net.addEventListener = function(type, listener) {};

/**
 * @param {'connect'|'disconnect'|'message'} type
 * @param {Function} listener
 */
bro.net.removeEventListener = function(type, listener) {};

/**
 * Listen on UDP `port`. Needs the `net` capability (docs/apps.md,
 * Permissions), asked as `udp-bind://0.0.0.0:<port>`; a refusal throws an
 * Error with `code: 'EACCES'` before anything is bound.
 * @param {number} port
 * @param {Function} [callback]
 */
bro.net.host = function(port, callback) {};

bro.net.unhost = function() {};

/** Alias of unhost(): stop listening. */
bro.net.closeHost = function() {};

/**
 * Whether host() is listening.
 * @returns {boolean}
 */
bro.net.isHosting = function() {};

/**
 * Connect to a host. Needs the `net` capability, asked as
 * `udp://<address>:<port>`; a refusal throws an Error with `code: 'EACCES'`
 * before anything is sent.
 * @param {string} address
 * @param {number} port
 * @param {Function} [callback]
 * @returns {number}
 */
bro.net.connect = function(address, port, callback) {};

/**
 * Closes the connection to one peer. `reason` is the application-defined
 * disconnect code (a 32-bit integer) the peer's ondisconnect receives, 0 when
 * omitted. Reliable messages sent before it still arrive, if they can within
 * half a second.
 *
 * ondisconnect also gets reasons that no app sent: 4001 when nothing was heard
 * for ten seconds (or nobody answered connect), 4002 when the peer speaks
 * another protocol, 4003 when the host is full.
 *
 * @param {number} peerId
 * @param {number} [reason=0]
 */
bro.net.disconnect = function(peerId, reason) {};

bro.net.disconnectAll = function() {};

/**
 * @param {number} peerId
 * @param {(string|ArrayBuffer|ArrayBufferView)} data
 * @param {(NetSendOptions|number|boolean)} [options]
 */
bro.net.send = function(peerId, data, options) {};

/**
 * @param {(string|ArrayBuffer|ArrayBufferView)} data
 * @param {(NetSendOptions|number|boolean)} [options]
 */
bro.net.broadcast = function(data, options) {};

/**
 * @param {number} peerId
 * @param {*} value
 * @param {(NetSendOptions|number|boolean)} [options]
 */
bro.net.sendClone = function(peerId, value, options) {};

/**
 * @param {*} value
 * @param {(NetSendOptions|number|boolean)} [options]
 */
bro.net.broadcastClone = function(value, options) {};

/**
 * The live connection ids, the same numbers onconnect / onmessage hand
 * out. A connection id is an unsigned 32-bit number, and each side has its
 * own for the same connection.
 * @returns {Array<number>}
 */
bro.net.peers = function() {};

/** Alias of `peers()`. @returns {Array<number>} */
bro.net.connections = function() {};

/**
 * @param {number} peerId
 * @returns {string}
 */
bro.net.getPeerAddress = function(peerId) {};

/**
 * @param {number} [peerId]
 * @returns {NetStats}
 */
bro.net.stats = function(peerId) {};

/**
 * @param {number} peerId
 * @returns {NetStats}
 */
bro.net.getPeerStats = function(peerId) {};

/**
 * Make the network to one peer worse than it is, for testing. Applies to what
 * this side sends and to what it receives.
 * @param {number} peerId
 * @param {number} chance - 0..1, of losing a packet
 * @param {number} latencyMin - Milliseconds added, each way
 * @param {number} latencyMax - Each packet gets between the two, so they may overtake each other
 */
bro.net.setPeerSimulatedLoss = function(peerId, chance, latencyMin, latencyMax) {};

// ── Rollback netcode ─────────────────────────────────────────────────────────
//
// A rollback session runs a game's fixed-step tick for every player's input,
// predicting inputs that have not arrived (a player's last confirmed input,
// else 0) and, when a real input differs from the prediction, restoring the
// snapshot of that frame and resimulating to the present. The session moves
// no packets: the game sends its own input each frame (bro.net.send, a
// netroom, a simulated pipe) and hands what arrives to receiveRemoteInput.
// It does no I/O and needs no capability.
//
// The tick is checked before the session starts by bronze's determinism lint
// (bro.net.verifyDeterministic): no Date / performance.now / Math.random, no
// for..in, no reads of outer or global state, no host I/O. A tick that fails
// throws unless `allowUnverified` is set. Floating-point math is the
// platform's: peers on one machine replay bit for bit, peers on different
// CPUs may not, and the checksums catch it.
//
// Each frame's state is captured as bytes (serializeState, else a typed
// array's bytes, else JSON) and hashed with 64-bit FNV-1a; `checksumHex` is
// that hash. Peers compare checksums to detect a desync.

/**
 * One finding of the determinism lint.
 * @typedef {Object} DeterminismHazard
 * @property {string} kind - "wall-clock-time", "unseeded-prng", "object-iteration-order",
 *   "external-state-access", "parse-error"; capsules add "sandbox-escape" (a host I/O
 *   name in the source) and "division-by-zero"
 * @property {string} message
 * @property {string} remediation
 * @property {string} functionName
 * @property {number} line - 1-based, in the source checked
 * @property {number} column
 */

/**
 * @typedef {Object} DeterminismAudit
 * @property {boolean} determinismLintPassed
 * @property {boolean} valid - Same as determinismLintPassed
 * @property {boolean} hazardFree
 * @property {number} hazardCount
 * @property {Array<DeterminismHazard>} hazards
 * @property {string} certificateHash - SHA-256 hex of the source that passed ("" when it failed)
 * @property {string} errorSummary
 */

/**
 * Run the determinism lint on a tick function (its source) or a source string.
 * @param {(Function|string)} fnOrSource
 * @returns {DeterminismAudit}
 */
bro.net.verifyDeterministic = function(fnOrSource) {};

/**
 * @typedef {Object} RollbackSessionOptions
 * @property {Function} tick - `(state, inputs, frame) => state|void`: advance `state` one
 *   frame; `inputs[p]` is player p's int32 input. Returning an object replaces the state.
 *   (Also accepted as the first argument: `createRollbackSession(tick, opts)`.)
 * @property {number} [playerCount=2] - 1..32
 * @property {number} [localPlayerId=0]
 * @property {number} [maxRollbackFrames=64] - Snapshot ring length (4..4096). An input
 *   older than the ring cannot be applied; the divergence then shows as a desync.
 * @property {(Object|TypedArray)} [initialState] - Default: an Int32Array of stateSize bytes
 * @property {number} [stateSize=64] - Bytes, for the default state
 * @property {Function} [serializeState] - `(state) => Uint8Array`, the bytes snapshotted and hashed
 * @property {Function} [deserializeState] - `(bytes, state) => state|void`, restores a snapshot
 * @property {boolean} [allowUnverified=false] - Start even when the lint fails
 */

/**
 * @typedef {Object} RollbackAdvance
 * @property {number} frame - The frame now current
 * @property {string} checksumHex - Hash of the state after the tick
 * @property {number} checksumLow32
 * @property {(Object|TypedArray)} state
 */

/**
 * @typedef {Object} RollbackRemoteResult
 * @property {boolean} rolledBack
 * @property {number} framesResimulated
 * @property {number} currentFrame
 * @property {string} currentChecksum
 * @property {boolean} desyncDetected
 */

/**
 * A running rollback session (bro.net.createRollbackSession).
 */
class RollbackSession {
  /** @readonly @type {boolean} */
  determinismLintPassed;
  /** @readonly @type {Array<DeterminismHazard>} */
  hazards;
  /** @readonly @type {string} */
  certificateHash;
  /** @readonly @type {boolean} */
  desyncDetectionEnabled;
  /** @readonly @type {number} */
  playerCount;
  /** @readonly @type {number} */
  localPlayerId;
  /** @readonly @type {number} */
  maxRollbackFrames;
  /** The live state object. @type {(Object|TypedArray)} */
  state;
  /** @readonly @type {number} */
  currentFrame;
  /** @readonly @type {number} */
  rollbackCount;
  /** @readonly @type {number} */
  totalFramesResimulated;
  /** Set once any checksum disagreed; it stays set. @readonly @type {boolean} */
  desyncDetected;
  /** Hash of the current state. @readonly @type {string} */
  checksumHex;

  /**
   * Run the tick for the current frame. `input` is the local player's input
   * (a number), or every player's (an array or Int32Array) for a local game;
   * players not given are predicted.
   * @param {(number|Array<number>|Int32Array)} input
   * @returns {RollbackAdvance}
   */
  advanceFrame(input) {}

  /**
   * A peer's real input for `frame` (the frame it was advanced from). When it
   * differs from what was predicted, the session rolls back to `frame` and
   * resimulates. `checksumHex`, the peer's hash after that frame's tick, is
   * compared with this session's: a mismatch sets desyncDetected. The
   * arguments may also be one object `{ frame, playerId, input, checksumHex }`.
   * @param {number} frame
   * @param {number} playerId
   * @param {number} input
   * @param {string} [checksumHex]
   * @returns {RollbackRemoteResult}
   */
  receiveRemoteInput(frame, playerId, input, checksumHex) {}

  /**
   * Compare a peer's checksum for `frame` with this session's; a mismatch
   * sets desyncDetected.
   * @param {number} frame
   * @param {string} checksumHex
   * @returns {boolean}
   */
  verifyPeerChecksum(frame, checksumHex) {}

  /**
   * @param {number} [frame] - Default: the current frame
   * @returns {string} The snapshot's checksum, "" when the frame left the ring
   */
  stateHash(frame) {}

  /**
   * @param {number} [frame]
   * @returns {({frame: number, checksumHex: string, checksumLow32: number, inputs: Array<number>}|null)}
   */
  getSnapshot(frame) {}

  /**
   * @returns {{currentFrame: number, rollbackCount: number, totalFramesResimulated: number,
   *   determinismLintPassed: boolean, desyncDetectionEnabled: boolean, certificateHash: string,
   *   desyncDetected: boolean}}
   */
  getStats() {}

  /**
   * The initial state, every frame's inputs and the final checksum, as bytes.
   * @returns {Uint8Array}
   */
  exportReplay() {}

  /**
   * Replay an exported replay through this session's tick from its initial
   * state and compare the final checksum.
   * @param {Uint8Array} replay
   * @returns {{ok: boolean, framesSimulated: number, expectedChecksum: string,
   *   actualChecksum: string, determinismLintPassed: boolean}}
   */
  verifyReplay(replay) {}

  /** Release the session's snapshots. */
  destroy() {}
}

/**
 * Start a rollback session. Throws when the tick fails the determinism lint,
 * unless `allowUnverified`.
 * @param {(RollbackSessionOptions|Function)} optsOrTick
 * @param {RollbackSessionOptions} [opts] - With a tick function first
 * @returns {RollbackSession}
 */
bro.net.createRollbackSession = function(optsOrTick, opts) {};

// ── Code capsules ────────────────────────────────────────────────────────────
//
// A capsule carries a function's source to a peer with its SHA-256 digest and
// the determinism lint's verdict. verifyCapsule re-checks it from scratch: a
// digest, certificate or lint claim the source does not earn marks it
// tampered. A capsule's own digest says nothing about who wrote it (anyone can
// seal new code), and the lint is not a sandbox: code that passes it can still
// reach globals (e.g. through `(0).constructor.constructor`). So
// loadVerifiedCapsule, which runs the code in the page with all the app's
// access, requires the receiver to pin the code it trusts by digest.

/**
 * @typedef {Object} VerifiedCapsule
 * @property {number} version
 * @property {string} source
 * @property {string} entryName
 * @property {string} authorId
 * @property {boolean} determinismLintPassed
 * @property {boolean} hazardFree
 * @property {number} hazardCount
 * @property {Array<DeterminismHazard>} hazards
 * @property {string} sha256 - Hex digest of `source`
 * @property {string} certificateHash
 * @property {string} [errorSummary]
 */

/**
 * @typedef {Object} CapsulePolicy
 * @property {boolean} [requireDeterminismLint=true]
 * @property {boolean} [requireHazardFree=true]
 * @property {string} [expectedSha256] - The digest of code the receiver trusts
 * @property {string} [expectedCertificateHash]
 */

/**
 * @typedef {Object} CapsuleVerifyResult
 * @property {boolean} valid
 * @property {boolean} tampered
 * @property {boolean} determinismLintPassed
 * @property {boolean} hazardFree
 * @property {number} hazardCount
 * @property {Array<DeterminismHazard>} hazards
 * @property {string} sha256 - Recomputed from the source
 * @property {string} certificateHash - Recomputed
 * @property {string} reason - Why it is not valid ("" when it is)
 */

/**
 * Seal a function (its source) or a source string. Options may come first
 * instead, as `{ source, entryName, authorId, strict }`.
 * @param {(Function|string|Object)} fnOrSource
 * @param {{entryName?: string, authorId?: string, strict?: boolean}} [opts] - `strict`
 *   throws when the lint fails instead of returning the hazards
 * @returns {VerifiedCapsule}
 */
bro.net.createVerifiedCapsule = function(fnOrSource, opts) {};

/**
 * Re-check a capsule (object or its JSON) against its own claims and `policy`.
 * @param {(VerifiedCapsule|string)} capsule
 * @param {CapsulePolicy} [policy]
 * @returns {CapsuleVerifyResult}
 */
bro.net.verifyCapsule = function(capsule, policy) {};

/**
 * Verify a capsule and instantiate its entry function in this realm. Throws
 * unless `policy.expectedSha256` or `policy.expectedCertificateHash` is given
 * and matches, or when verification fails.
 * @param {(VerifiedCapsule|string)} capsule
 * @param {CapsulePolicy} policy
 * @returns {{valid: boolean, tampered: boolean, fn: Function, entryName: string, authorId: string,
 *   determinismLintPassed: boolean, hazardFree: boolean, sha256: string, certificateHash: string,
 *   hazards: Array<DeterminismHazard>}}
 */
bro.net.loadVerifiedCapsule = function(capsule, policy) {};


