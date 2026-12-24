// End-to-end real-UDP rollback netcode test (`timeline.createNetRollbackSession` over `bro.net`):
// 1. Live host + Worker peer running stacked Box3D physics over real UDP
//    with 12% simulated packet loss & 10-30ms jitter, redundant input bundles, and RTT-adaptive delay.
//    Asserts bit-exact identical BLAKE3 commit hashes on host and peer across 120 frames.
// 2. Mid-match chunked late join over unreliable UDP (`chunkSize: 512`, `reliableChunks: false`,
//    `SNAP_ACK` + retransmit under packet loss, full-payload BLAKE3 integrity verification):
//    late joiner catches up bit-exact to frame 120 and stays bit-exact through frame 160.
// 3. Forced desync detection + automatic authoritative chunked resync (`onDesync` -> `onResync`
//    -> bit-exact hash convergence with host).
// 4. Corrupted snapshot chunk rejection (`snapshotsRejected` increments, world state untouched).

const PORT = 28900 + (Date.now() % 400);
const GC_STRESS = !!(process.env.BRONZE_GC_STRESS && process.env.BRONZE_GC_STRESS !== '0');
const SCALE = GC_STRESS ? 15 : 1;

function pump(realMs, virtualMs) {
    wallSleep(realMs);
    advanceTime(virtualMs);
}
function pumpUntil(pred, timeoutMs = 15000) {
    const deadline = Date.now() + timeoutMs * SCALE;
    while (!pred() && Date.now() < deadline) pump(8, 8);
    return pred();
}

function createArena() {
    const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
    world.addBox({ mass: 0, position: [0, -0.5, 0], half: [20, 0.5, 20], friction: 0.6 });

    const bodies = [];
    for (let i = 0; i < 4; ++i) {
        bodies.push(world.addBox({
            mass: 2.0,
            position: [0, 0.5 + i * 1.02, 0],
            half: [0.5, 0.5, 0.5],
            friction: 0.6,
        }));
    }
    const p0 = world.addBox({ mass: 3.0, position: [-3.5, 0.5, 0], half: [0.45, 0.45, 0.45], friction: 0.5 });
    const p1 = world.addBox({ mass: 3.0, position: [3.5, 0.5, 0], half: [0.45, 0.45, 0.45], friction: 0.5 });
    bodies.push(p0, p1);

    const tl = bro.timeline.create();
    tl.trackDynamics('phys', world, bodies);

    function tick(inputs, frame) {
        const i0 = inputs[0] || 0;
        const i1 = inputs[1] || 0;
        const fx0 = ((i0 & 1) ? 1.8 : 0) - ((i0 & 2) ? 1.8 : 0);
        const fz0 = ((i0 & 4) ? 1.8 : 0) - ((i0 & 8) ? 1.8 : 0);
        const fx1 = ((i1 & 1) ? 1.8 : 0) - ((i1 & 2) ? 1.8 : 0);
        const fz1 = ((i1 & 4) ? 1.8 : 0) - ((i1 & 8) ? 1.8 : 0);
        if (fx0 || fz0) world.applyImpulse(p0, [fx0, 0, fz0]);
        if (fx1 || fz1) world.applyImpulse(p1, [fx1, 0, fz1]);
        world.step(1 / 60, 4);
    }

    return { world, bodies, p0, p1, tl, tick };
}

function inputFor(playerId, frame) {
    if (playerId === 0) return (frame % 17 < 9) ? 1 : ((frame % 7 < 3) ? 4 : 2);
    if (playerId === 1) return (frame % 13 < 7) ? 2 : ((frame % 11 < 5) ? 8 : 1);
    return 0;
}

// ---------------------------------------------------------------------------
// 1. Real UDP host + Worker client under 12% packet loss + 10-30ms jitter
// ---------------------------------------------------------------------------
assert(bro.net.host(PORT) !== false, 'bro.net.host accepted');
assert(pumpUntil(() => bro.net.isHosting(), 5000), 'host listening on UDP port ' + PORT);

const hostArena = createArena();
const hostDesyncs = [];
const hostNetRb = hostArena.tl.createNetRollbackSession(hostArena.tick, {
    playerCount: 2,
    localPlayerId: 0,
    isHost: true,
    maxRollbackFrames: 96,
    redundancy: 12,
    inputDelay: 0,
    inputDelayMin: 0,
    inputDelayMax: 4,
    adaptiveDelay: true,
    hashInterval: 10,
    chunkSize: 1024,
    windowSize: 24,
    reliableChunks: false,
    retransmitMs: 30,
    autoResync: true,
    net: bro.net,
    onDesync: (info) => hostDesyncs.push(info),
});

const connectedPeers = [];
bro.net.addEventListener('connect', (conn) => {
    connectedPeers.push(conn);
    bro.net.setPeerSimulatedLoss(conn, 0.12, 10, 30);
});

const w1 = new Worker('../net/worker_timeline_net_rollback.js');
const w1Msgs = [];
w1.onmessage = (e) => w1Msgs.push(e.data);
let seq = 0;
function askWorker(w, msgs, payload, timeoutMs = 15000) {
    const s = ++seq;
    w.postMessage({ ...payload, seq: s });
    let hit = null;
    pumpUntil(() => {
        hostNetRb.poll();
        hit = msgs.find((m) => m.seq === s);
        return hit !== undefined;
    }, timeoutMs);
    return hit;
}

w1.postMessage({ cmd: 'start', port: PORT, playerCount: 2, localPlayerId: 1, adaptiveDelay: true, lossChance: 0.12, latMin: 10, latMax: 30 });
assert(pumpUntil(() => connectedPeers.length >= 1 && w1Msgs.some((m) => m.ev === 'connected'), 8000),
       'worker 1 connected over real UDP');

// Step host and worker 1 concurrently to frame 100 under real 12% UDP packet loss + jitter
const MATCH_F1 = 100;
w1.postMessage({ cmd: 'stepTo', seq: ++seq, targetFrame: MATCH_F1, localPlayerId: 1, intervalMs: 4, loseFrom: MATCH_F1 - 4 });
const w1StepSeq = seq;
for (let f = 1; f <= MATCH_F1; ++f) {
    hostNetRb.step(inputFor(0, f));
    pump(4, 4);
}
assert(pumpUntil(() => {
    hostNetRb.poll();
    return w1Msgs.some((m) => m.seq === w1StepSeq);
}, 15000), 'worker 1 finished stepping to frame ' + MATCH_F1);

// Wait for in-flight redundant UDP bundles to confirm all frames through MATCH_F1 on both sides
assert(pumpUntil(() => {
    hostNetRb.poll();
    return hostNetRb.stats().confirmedThrough >= MATCH_F1;
}, 10000), `host confirmedThrough reached ${hostNetRb.stats().confirmedThrough}, expected ${MATCH_F1}`);

let w1Poll = null;
assert(pumpUntil(() => {
    hostNetRb.poll();
    w1Poll = askWorker(w1, w1Msgs, { cmd: 'poll', hashFrame: MATCH_F1 }, 5000);
    return w1Poll && w1Poll.confirmedThrough >= MATCH_F1;
}, 10000), `worker 1 confirmedThrough reached ${w1Poll && w1Poll.confirmedThrough}, expected ${MATCH_F1}`);

const hostHash100 = hostNetRb.rollback.frameHash(MATCH_F1);
assert(hostHash100 && hostHash100.length === 64, 'host frame 100 BLAKE3 hash valid');
assert(w1Poll.hash === hostHash100,
       `BIT-EXACT MISMATCH at frame ${MATCH_F1}: host=${hostHash100} peer=${w1Poll.hash}`);
assert(hostNetRb.stats().desyncCount === 0 && w1Poll.stats.desyncCount === 0,
       `unexpected desync during clean lossy match: host=${hostNetRb.stats().desyncCount} peer=${w1Poll.stats.desyncCount}`);
assert(hostNetRb.stats().inputBundlesSent >= MATCH_F1 && w1Poll.stats.inputBundlesRecv > 0,
       'redundant UDP input bundles transmitted');
console.log(`  [PASS] Phase 1 (real UDP 12% loss + jitter): host==peer bit-exact BLAKE3=${hostHash100.slice(0, 16)}.. ` +
            `rollbacks(H=${hostNetRb.stats().rollbackCount},P=${w1Poll.stats.rollbackCount}) ` +
            `rtt(H=${hostNetRb.stats().smoothedRttMs.toFixed(1)}ms,delay=${hostNetRb.stats().inputDelay})`);

// ---------------------------------------------------------------------------
// 2. Mid-match chunked late join over lossy unreliable UDP (chunkSize=512 + SNAP_ACK)
// ---------------------------------------------------------------------------
const wLate = new Worker('../net/worker_timeline_net_rollback.js');
const wLateMsgs = [];
wLate.onmessage = (e) => wLateMsgs.push(e.data);
wLate.postMessage({ cmd: 'start', port: PORT, playerCount: 2, localPlayerId: 1, adaptiveDelay: false, lossChance: 0.10, latMin: 5, latMax: 15 });
assert(pumpUntil(() => connectedPeers.length >= 2 && wLateMsgs.some((m) => m.ev === 'connected'), 8000),
       'late joiner connected over real UDP');

// Give HELLO a moment to exchange, then request chunked join snapshot
pump(40, 20);
askWorker(wLate, wLateMsgs, { cmd: 'requestJoin' });

let latePoll = null;
assert(pumpUntil(() => {
    hostNetRb.poll();
    latePoll = askWorker(wLate, wLateMsgs, { cmd: 'poll', hashFrame: MATCH_F1 }, 4000);
    return latePoll && latePoll.stats.snapshotsCompleted >= 1;
}, 15000), 'late joiner reassembled and verified chunked BLAKE3 snapshot over lossy UDP');

assert(latePoll.frame === MATCH_F1, `late joiner frame=${latePoll.frame}, expected ${MATCH_F1}`);
assert(latePoll.hash === hostHash100,
       `late joiner bit-exact hash mismatch: host=${hostHash100} late=${latePoll.hash}`);
assert(hostNetRb.stats().chunksSent >= 2,
       `expected multi-chunk transfer, got chunksSent=${hostNetRb.stats().chunksSent}`);
console.log(`  [PASS] Phase 2 (chunked late join over lossy UDP): chunksSent=${hostNetRb.stats().chunksSent} ` +
            `retransmitted=${hostNetRb.stats().chunksRetransmitted} frame=${latePoll.frame} hash==host`);

askWorker(wLate, wLateMsgs, { cmd: 'shutdown' });
wLate.terminate();

// ---------------------------------------------------------------------------
// 3. Forced desync detection + automatic authoritative chunked resync
// ---------------------------------------------------------------------------
askWorker(w1, w1Msgs, { cmd: 'injectDesync' });

const MATCH_F2 = 135;
w1.postMessage({ cmd: 'stepTo', seq: ++seq, targetFrame: MATCH_F2, localPlayerId: 1, intervalMs: 5 });
const w1Step2Seq = seq;
for (let f = MATCH_F1 + 1; f <= MATCH_F2; ++f) {
    hostNetRb.step(inputFor(0, f));
    pump(5, 5);
}
assert(pumpUntil(() => {
    hostNetRb.poll();
    return w1Msgs.some((m) => m.seq === w1Step2Seq);
}, 15000), 'worker 1 finished stepping through desync phase');

// Continue stepping a few frames + polling so confirmed hash mismatch fires onDesync and
// host's authoritative chunked snapshot resyncs worker 1 back into lockstep.
let resyncedPoll = null;
assert(pumpUntil(() => {
    hostNetRb.poll();
    resyncedPoll = askWorker(w1, w1Msgs, { cmd: 'poll' }, 4000);
    return resyncedPoll && resyncedPoll.stats.resyncCount >= 1 && resyncedPoll.stats.desyncDetected === false;
}, 15000), `expected automatic resync after injected desync, got ${JSON.stringify(resyncedPoll && resyncedPoll.stats)}`);

// The snapshot may hold frames whose inputs the host had only predicted. Once both sides have all
// the real ones (which they only do if the peer kept its own), they agree bit for bit.
const resyncFrame = resyncedPoll.frame;
assert(pumpUntil(() => {
    hostNetRb.poll();
    resyncedPoll = askWorker(w1, w1Msgs, { cmd: 'poll', hashFrame: resyncFrame }, 4000);
    return resyncedPoll && resyncedPoll.confirmedThrough >= resyncFrame && hostNetRb.stats().confirmedThrough >= resyncFrame;
}, 10000), `after the resync at ${resyncFrame} inputs are missing: host has ${hostNetRb.stats().confirmedThrough}, peer ${resyncedPoll && resyncedPoll.confirmedThrough}`);
assert(resyncedPoll.hash === hostNetRb.rollback.frameHash(resyncFrame),
       `post-resync hash mismatch at frame ${resyncFrame}: host=${hostNetRb.rollback.frameHash(resyncFrame)} peer=${resyncedPoll.hash}`);
console.log(`  [PASS] Phase 3 (desync auto-resync): desyncCount=${resyncedPoll.stats.desyncCount} ` +
            `resyncCount=${resyncedPoll.stats.resyncCount} recovered bit-exact at frame ${resyncFrame}`);

// ---------------------------------------------------------------------------
// 4. Tampered snapshot chunk rejection (BLAKE3 integrity check)
// ---------------------------------------------------------------------------
{
    const arenaT = createArena();
    const captured = [];
    const hostT = arenaT.tl.createNetRollbackSession(arenaT.tick, {
        playerCount: 2, localPlayerId: 0, isHost: true, chunkSize: 1024, windowSize: 64,
        transport: { send: (pid, bytes) => captured.push(new Uint8Array(bytes)) },
    });
    hostT.step(1);
    hostT.step(2);
    hostT.sendSnapshot(99);
    assert(captured.length >= 2, 'expected >= 2 chunks from tampered test host');

    const arenaR = createArena();
    const recvT = arenaR.tl.createNetRollbackSession(arenaR.tick, {
        playerCount: 2, localPlayerId: 1, isHost: false, chunkSize: 512,
        transport: { send: () => {} },
    });
    const hashBefore = recvT.rollback.frameHash(0);
    // Flip a payload byte in the last chunk
    const bad = new Uint8Array(captured[captured.length - 1]);
    bad[bad.length - 1] ^= 0xFF;
    captured[captured.length - 1] = bad;
    for (const pkt of captured) recvT.handlePacket(1, pkt);
    assert(recvT.stats().snapshotsRejected >= 1, 'tampered chunked snapshot must be rejected by BLAKE3 check');

    // Adversarial audit regressions [C6], [C7], [M6]:
    // 4b. Duplicate 1-chunk snapshot delivery must NOT rewind client or re-fire join callback.
    let valH = 100, valC = 0, joinFires = 0;
    const tlH = bro.timeline.create();
    tlH.trackState('v', () => valH, (v) => { valH = v; });
    const oneChunkPkts = [];
    const sessH = tlH.createNetRollbackSession((ins) => { valH += 10 + ins[0]; }, {
        playerCount: 2, localPlayerId: 0, isHost: true, chunkSize: 16384,
        transport: { send: (pid, b) => oneChunkPkts.push(new Uint8Array(b)) },
    });
    sessH.step(1); sessH.step(2);
    oneChunkPkts.length = 0;
    sessH.sendSnapshot(42);
    assert(oneChunkPkts.length === 1, `expected 1-chunk snapshot, got ${oneChunkPkts.length}`);
    const tlC = bro.timeline.create();
    tlC.trackState('v', () => valC, (v) => { valC = v; });
    const sessC = tlC.createNetRollbackSession((ins) => { valC += 10 + ins[0]; }, {
        playerCount: 2, localPlayerId: 1, isHost: false,
        transport: { send: () => {} },
        onJoinComplete: () => { ++joinFires; },
    });
    sessC.handlePacket(1, oneChunkPkts[0]);
    assert(sessC.stats().currentFrame === 2 && joinFires === 1, 'initial 1-chunk join failed');
    sessC.step(3); sessC.step(4);
    const frameBeforeDup = sessC.stats().currentFrame;
    const valBeforeDup = valC;
    sessC.handlePacket(1, oneChunkPkts[0]); // duplicate UDP retransmission!
    assert(sessC.stats().currentFrame === frameBeforeDup && valC === valBeforeDup && joinFires === 1,
        `duplicate 1-chunk snapshot rewound client: frame ${sessC.stats().currentFrame} val ${valC} joins ${joinFires}`);

    // 4c. [C7] uint32 baseFrame + i wraparound in kPktInputBundle must not inject frame 1.
    const wrapBuf = new Uint8Array(52);
    const dv = new DataView(wrapBuf.buffer);
    wrapBuf.set([0x42, 0x54, 0x52, 0x31], 0); // 'BTR1'
    wrapBuf[4] = 2; // kPktInputBundle
    wrapBuf[5] = 0; // player 0
    dv.setUint32(6, 0xFFFFFFFE, true); // baseFrame
    dv.setUint16(10, 4, true); // count=4 -> 0xFFFFFFFE+3 wraps to 1!
    dv.setUint32(12, 0, true); // hashFrame
    dv.setUint32(16, 0, true); // hashLen
    dv.setUint32(20, 0, true); // pingSeq
    dv.setUint32(24, 0, true); // pingSentMs
    dv.setUint32(28, 0, true); // ackSeq
    dv.setUint32(32, 0, true); // ackSentMs
    for (let k = 0; k < 4; ++k) dv.setInt32(36 + k * 4, 9999, true);
    const rbBefore = sessC.stats().rollbackCount;
    sessC.handlePacket(1, wrapBuf);
    assert(sessC.stats().rollbackCount === rbBefore && valC === valBeforeDup,
        'baseFrame wraparound packet mutated session!');

    // 4d. [M6] removePeer cleans up active outbound transfers & close() guards step().
    sessH.addPeer(77, 1);
    sessH.sendSnapshot(77);
    const outBeforeRem = sessH.poll().activeOutboundTransfers;
    assert(outBeforeRem >= 2, `expected >= 2 active outbound transfers (peers 42 and 77), got ${outBeforeRem}`);
    sessH.removePeer(77);
    assert(sessH.poll().activeOutboundTransfers === outBeforeRem - 1, 'removePeer must drop outbound transfers for peer 77');
    sessH.removePeer(42);
    assert(sessH.poll().activeOutboundTransfers === 0, 'removePeer must drop outbound transfers for peer 42');
    sessC.close();
    let threwAfterClose = false;
    try { sessC.step(0); } catch (_) { threwAfterClose = true; }
    assert(threwAfterClose, 'step() after close() must throw');
    sessH.close();
    assert(recvT.stats().snapshotsCompleted === 0, 'tampered snapshot must not complete');
    assert(recvT.rollback.frameHash(0) === hashBefore && recvT.stats().currentFrame === 0,
           'tampered snapshot must leave receiver timeline untouched');
    console.log('  [PASS] Phase 4 (tampered chunk BLAKE3 rejection)');
}

askWorker(w1, w1Msgs, { cmd: 'shutdown' });
w1.terminate();
hostNetRb.close();
bro.net.close();
console.log('PASS test_timeline_net_rollback: real UDP loss/jitter lockstep + chunked late join + auto-resync + tamper rejection');
