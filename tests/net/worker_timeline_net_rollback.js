// Worker peer for tests/net/test_timeline_net_rollback.js
// Runs a full Box3D physics world + bro.timeline + TimelineNetRollbackSession
// connected to the host over real bro.net UDP loopback.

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

    let corruptFrame = -1;
    function tick(inputs, frame) {
        const i0 = inputs[0] || 0;
        const i1 = inputs[1] || 0;
        const fx0 = ((i0 & 1) ? 1.8 : 0) - ((i0 & 2) ? 1.8 : 0);
        const fz0 = ((i0 & 4) ? 1.8 : 0) - ((i0 & 8) ? 1.8 : 0);
        const fx1 = ((i1 & 1) ? 1.8 : 0) - ((i1 & 2) ? 1.8 : 0);
        const fz1 = ((i1 & 4) ? 1.8 : 0) - ((i1 & 8) ? 1.8 : 0);
        if (fx0 || fz0) world.applyImpulse(p0, [fx0, 0, fz0]);
        if (fx1 || fz1) world.applyImpulse(p1, [fx1, 0, fz1]);
        if (frame === corruptFrame) {
            world.applyImpulse(bodies[0], [45.0, 25.0, -15.0]);
        }
        world.step(1 / 60, 4);
    }

    return { world, bodies, p0, p1, tl, tick, setCorruptFrame: (f) => { corruptFrame = f; } };
}

function inputFor(playerId, frame) {
    if (playerId === 0) return (frame % 17 < 9) ? 1 : ((frame % 7 < 3) ? 4 : 2);
    if (playerId === 1) return (frame % 13 < 7) ? 2 : ((frame % 11 < 5) ? 8 : 1);
    return 0;
}

let arena = null;
let netRb = null;
let hostConn = null;
let desyncEvents = [];
let joinEvents = [];
let resyncEvents = [];
let polling = 0;

onmessage = (e) => {
    const m = e.data;
    switch (m.cmd) {
        case 'start': {
            arena = createArena();
            netRb = arena.tl.createNetRollbackSession(arena.tick, {
                playerCount: m.playerCount || 2,
                localPlayerId: m.localPlayerId,
                isHost: false,
                maxRollbackFrames: 96,
                redundancy: 12,
                inputDelay: 0,
                inputDelayMin: 0,
                inputDelayMax: 4,
                adaptiveDelay: !!m.adaptiveDelay,
                hashInterval: 10,
                chunkSize: 1024,
                windowSize: 24,
                reliableChunks: false,
                retransmitMs: 30,
                autoResync: true,
                net: bro.net,
                onDesync: (info) => desyncEvents.push(info),
                onJoinComplete: (info) => joinEvents.push(info),
                onResync: (info) => {
                    arena.setCorruptFrame(-1);
                    resyncEvents.push(info);
                },
            });
            bro.net.addEventListener('connect', (conn) => {
                hostConn = conn;
                if (m.lossChance > 0) {
                    bro.net.setPeerSimulatedLoss(conn, m.lossChance, m.latMin || 5, m.latMax || 20);
                }
                postMessage({ ev: 'connected', conn });
            });
            bro.net.connect('127.0.0.1', m.port);
            // As an app does every frame, stepping or not: it is what repeats a last bundle that was lost.
            polling = setInterval(() => netRb.poll(), 8);
            break;
        }
        case 'stepTo': {
            const target = m.targetFrame;
            const pid = m.localPlayerId;
            const timer = setInterval(() => {
                const st = netRb.stats();
                netRb.poll();
                if (st.currentFrame < target) {
                    // The last frames are lost whole, so the host only gets them if the last bundle is repeated.
                    if (m.loseFrom === st.currentFrame + 1) bro.net.setPeerSimulatedLoss(hostConn, 1, 10, 30);
                    netRb.step(inputFor(pid, st.currentFrame + 1));
                } else {
                    clearInterval(timer);
                    if (m.loseFrom) bro.net.setPeerSimulatedLoss(hostConn, 0.12, 10, 30);
                    postMessage({
                        ev: 'stepped',
                        seq: m.seq,
                        frame: netRb.stats().currentFrame,
                        confirmedThrough: netRb.stats().confirmedThrough,
                        hash: netRb.rollback.frameHash(target),
                        stats: netRb.stats(),
                    });
                }
            }, m.intervalMs || 4);
            break;
        }
        case 'poll': {
            netRb.poll();
            const st = netRb.stats();
            postMessage({
                ev: 'polled',
                seq: m.seq,
                frame: st.currentFrame,
                confirmedThrough: st.confirmedThrough,
                hash: netRb.rollback.frameHash(m.hashFrame || st.currentFrame),
                stats: st,
                desyncEvents,
                joinEvents,
                resyncEvents,
            });
            break;
        }
        case 'requestJoin': {
            netRb.requestJoin(hostConn);
            postMessage({ ev: 'joinRequested', seq: m.seq });
            break;
        }
        case 'injectDesync': {
            // Inject persistent divergence at frame 105 (survives rollback resimulation!)
            arena.setCorruptFrame(m.frame || 105);
            postMessage({ ev: 'desyncInjected', seq: m.seq });
            break;
        }
        case 'shutdown': {
            clearInterval(polling);
            if (netRb) netRb.close();
            bro.net.close();
            postMessage({ ev: 'closed', seq: m.seq });
            break;
        }
    }
};
