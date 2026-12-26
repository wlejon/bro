// timeline.createMatch over bro.net: two players on real UDP with losses and jitter. The other
// joins a game under way, comes to play a slightly different one, and is restored; and both
// have the same world, to the bit, in every settled frame that is compared.
// @realtime
import { makeArena, pressed } from "./match_arena.js";

const PORT = 28900 + (Date.now() % 400);
const SCALE = bro.__gcStress ? 15 : 1;

const arena = makeArena(), events = [];
assert(bro.net.host(PORT) !== false, 'hosts');
bro.net.addEventListener('connect', (conn) => bro.net.setPeerSimulatedLoss(conn, 0.1, 10, 30));
const match = arena.tl.createMatch(arena.tick, { me: 0, hashEvery: 10, ondiverged: () => events.push('diverged') });

let next = performance.now(), answer = null;
const worker = new Worker('../net/match_worker.js');
worker.onmessage = (e) => { answer = e.data; };

// (The seconds only end a game that hangs: a small machine takes three times as long for each frame.)
function play(until, what, seconds = 40) {
    const end = Date.now() + seconds * 1000 * SCALE;
    while (!until()) {
        assert(Date.now() < end, `never: ${what}; host ${JSON.stringify(match.stats())}, other ${JSON.stringify(answer)}`);
        if (Date.now() >= end) break;
        wallSleep(2);
        advanceTime(2);
        if (performance.now() >= next) { next += 1000 / 60; match.step(pressed(0, match.stats().frame + 1)); }
    }
}
function ask(at) {
    answer = null;
    worker.postMessage({ at });
    play(() => answer, 'an answer');
    return answer;
}
/// Plays until the other has a newly settled frame that can be compared, and compares it.
function same(what) {
    const from = Math.ceil(match.stats().frame / 10) * 10 + 10;
    let a = null;
    play(() => match.stats().settled >= from && (a = ask(from)).hash, what);
    assert(a.hash === match.hashAt(from), `${what}: frame ${from} differs`);
    return a;
}

play(() => match.stats().frame > 300, 'a while alone');
worker.postMessage({ join: PORT });
const joined = same('after joining');
// (It may have caught up on the inputs alone by then, with the state still on its way.)
const joinedAt = Date.now();
play(() => ask(0).events.length, 'the state comes');
console.log(`the state came ${Date.now() - joinedAt} ms after both had the same frames`);
assert(answer.events.join() === 'restored', `joined with the state, once: ${answer.events}`);
const real = match.inputsAt(joined.at);
assert(real[1] === pressed(1, joined.at) || real[1] === pressed(1, joined.at - joined.stats.delay), `the other's input counts: ${real}`);

worker.postMessage({ bend: true });
play(() => events.length && ask(0).events.length === 3, 'the difference is found and mended');
assert(answer.events.join() === 'restored,diverged,restored' && events.join() === 'diverged', `both are told once: ${answer.events}; ${events}`);
const after = same('after being restored');

worker.postMessage({ end: true });
play(() => answer && answer.ended, 'the end');
match.close();
bro.net.unhost();
worker.terminate();
console.log(`PASS test_timeline_match_net: ${match.stats().frame} frames, rtt ${after.stats.rttMs.toFixed(0)} ms, rollbacks ${match.stats().rollbacks} / ${after.stats.rollbacks}`);
