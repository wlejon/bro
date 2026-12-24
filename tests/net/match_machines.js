// One game of timeline.createMatch between computers, through everything that can go wrong.
//
//   bro-headless --grant net tests/test_app tests/net/match_machines.js -- host
//   bro-headless --grant net tests/test_app tests/net/match_machines.js -- join <address> <player: 1 or 2>
//
// The host waits for both, says what happens next, and after each part compares everybody's
// world (the hash of a settled frame) and looks for every tap that was made in it. All of it
// takes about two minutes. Two joining from the host's own computer do as well.
import { makeArena, pressed } from "./match_arena.js";

const PORT = 28777, TALK = 7, PLAYERS = 3, EVERY = 15;
const [role, address, seat] = scriptArgs.filter((a) => a !== '--');
const hosting = role === 'host', me = hosting ? 0 : Number(seat);
assert(hosting || (address && me > 0 && me < PLAYERS), 'host, or join <address> <player>');

let arena, match, events = [], taps = [], tap = 0, still = false, next = Date.now();

function begin() {
    arena = makeArena(PLAYERS);
    match = arena.tl.createMatch(arena.tick, {
        players: PLAYERS, me, hashEvery: EVERY,
        ondiverged: () => events.push('diverged'), onrestored: () => events.push('restored'),
    });
}

/// One turn of the loop. Every 20th frame has a tap of its own number, for that frame only.
function turn() {
    wallSleep(1);
    advanceTime(1);
    if (Date.now() < next || still) return;
    next = Math.max(next + 1000 / 60, Date.now() - 100);
    const { frame, delay } = match.stats(), tapping = frame >= (taps.length ? taps[taps.length - 1].frame : 0) + 20;
    const ran = match.step(pressed(me, frame + 1) + (tapping ? (tap + 1) * 4 : 0));
    if (tapping && ran) taps.push({ n: ++tap, frame: match.stats().frame + delay });
}

const say = (to, what) => bro.net.send(to, JSON.stringify(what), { reliable: true, channel: TALK });
const report = (at) => ({ at, hash: match.hashAt(at), stats: match.stats(), events, taps: taps.filter((t) => t.frame > at - 300 && t.frame < at - 10) });

function join() {
    let conn = 0, due = [], over = false;
    const loss = (chance, least, most) => { if (conn) bro.net.setPeerSimulatedLoss(conn, chance, least, most); };
    const later = (ms, run) => due.push({ at: Date.now() + ms, run });
    const connect = () => bro.net.connect(address, PORT);
    bro.net.addEventListener('connect', (c) => { conn = c; say(c, { hello: me, on: `${process.platform} ${process.arch}` }); });
    bro.net.addEventListener('disconnect', () => { conn = 0; if (!over) later(200, connect); });
    bro.net.addEventListener('message', (c, data, channel) => {
        if (channel !== TALK) return;
        const m = JSON.parse(new TextDecoder().decode(data));
        if (m.weather) loss(...m.weather);
        if (m.cut) { loss(1, 0, 0); later(m.cut, () => loss(0, 0, 0)); }
        if (m.sleep) { still = true; later(m.sleep, () => { still = false; next = Date.now(); }); }
        if (m.bend) arena.bendAt(match.stats().frame + 5);
        if (m.restart) { match.close(); bro.net.disconnect(c); events = []; taps = []; begin(); conn = 0; later(200, connect); }
        if (m.events) events = [];
        if (m.at) {
            const answer = () => { if (match.stats().settled >= m.at && conn && match.hashAt(m.at)) say(conn, report(m.at)); else later(50, answer); };
            answer();
        }
        if (m.end) over = true;
    });
    begin();
    connect();
    while (!over) {
        for (const d of due.splice(0)) if (d.at <= Date.now()) d.run(); else due.push(d);
        turn();
    }
    for (let i = 0; i < 100; ++i) turn();
    console.log(`PASS player ${me} played ${match.stats().frame} frames`);
}

function host() {
    const conns = [], answers = [], on = [], seen = Array.from({ length: PLAYERS }, () => new Set());
    let looked = 0, failed = 0;
    bro.net.addEventListener('message', (c, data, channel) => {
        if (channel !== TALK) return;
        const m = JSON.parse(new TextDecoder().decode(data));
        if (m.hello) { conns[m.hello] = c; on[m.hello] = m.on; } else answers[conns.indexOf(c)] = m;
    });
    bro.net.addEventListener('disconnect', (c) => { const p = conns.indexOf(c); if (p > 0) conns[p] = 0; });
    assert(bro.net.host(PORT) !== false, 'hosts');
    begin();

    const play = (until, seconds) => {
        const end = Date.now() + seconds * 1000;
        while (!until()) {
            if (Date.now() > end) return false;
            turn();
            for (; looked < match.stats().settled; ++looked) match.inputsAt(looked + 1).forEach((v, p) => { if (v >> 2) seen[p].add(v >> 2); });
        }
        return true;
    };
    const wait = (seconds) => play(() => false, seconds);
    const both = [1, 2];
    const tell = (who, what) => { for (const p of who) if (conns[p]) say(conns[p], what); };

    /// Asks `who` for a frame settled from now on, and says whether they are in the same game.
    function compare(name, who, { mayLose = [], told = {} } = {}) {
        const at = Math.ceil((match.stats().frame + 30) / EVERY) * EVERY, from = Date.now(), wrong = [];
        for (const p of who) answers[p] = null;
        const asked = [];
        // Whoever has only just come back has a new connection to be asked on.
        const all = play(() => who.filter((p) => {
            if (conns[p] && asked[p] !== conns[p]) { asked[p] = conns[p]; say(conns[p], { at }); }
            return !(answers[p] && answers[p].at === at);
        }).length === 0 && match.stats().settled >= at, 40);
        if (!all) wrong.push(`no answer: ${who.filter((p) => !answers[p])}`);
        const mine = match.hashAt(at), lines = [];
        for (const p of who) {
            const a = answers[p];
            if (!a) continue;
            if (a.hash !== mine) wrong.push(`player ${p} is in another game at ${at}`);
            const lost = a.taps.filter((t) => !seen[p].has(t.n)).length;
            if (lost && !mayLose.includes(p)) wrong.push(`${lost} of player ${p}'s taps lost`);
            if (told[p] !== null && (told[p] || '') !== a.events.join()) wrong.push(`player ${p} was told "${a.events}", not "${told[p] || ''}"`);
            lines.push(`${p}: rtt ${a.stats.rttMs.toFixed(1)} ms, delay ${a.stats.delay}, back ${a.stats.rollbacks}x, taps ${a.taps.length - lost}/${a.taps.length}`);
        }
        failed += wrong.length ? 1 : 0;
        console.log(`${wrong.length ? 'WRONG' : 'ok   '} ${name}: frame ${at}, ${mine ? mine.slice(0, 12) : 'none'}, ${((Date.now() - from) / 1000).toFixed(1)} s; ${lines.join('; ')}${wrong.length ? ' <- ' + wrong.join(', ') : ''}`);
        tell(who, { events: true });
        for (const p of who) answers[p] = null;
        events = [];
    }

    console.log('waiting for players 1 and 2');
    if (!play(() => conns[1] && conns[2], 600)) { console.log('nobody came'); return 1; }
    console.log(`playing: 0 ${process.platform} ${process.arch}, 1 ${on[1]}, 2 ${on[2]}`);
    wait(3);
    compare('both joined a game under way', both, { mayLose: both, told: { 1: null, 2: null } });  // sent the state, or caught up from the start
    wait(8);
    compare('the network as it is', both);
    tell(both, { weather: [0.2, 20, 60] });
    wait(12);
    compare('a fifth of the packets lost, 20 to 60 ms late', both);
    tell(both, { weather: [0, 0, 0] });
    wait(4);
    compare('the network good again', both);
    tell([1], { cut: 500 });
    wait(2);
    compare('player 1 cut off for half a second', both);
    tell([2], { sleep: 5000 });
    wait(2);
    compare('player 2 asleep, 1 plays on', [1]);
    wait(6);
    compare('player 2 back after 5 seconds', both, { mayLose: [2], told: { 2: 'restored' } });
    tell([1], { cut: 15000 });
    wait(5);
    compare('player 1 cut off, 2 plays on', [2]);
    wait(14);
    compare('player 1 back after 15 seconds, on a new connection', both, { mayLose: [1], told: { 1: 'restored' } });
    tell([2], { bend: true });
    wait(5);
    if (events.join() !== 'diverged') { failed++; console.log(`WRONG the host was told "${events}" of the difference`); }
    compare('player 2 played another game, and was brought back', both, { told: { 2: 'diverged,restored' } });
    tell([1], { restart: true });
    conns[1] = 0;
    play(() => conns[1], 20);
    wait(3);
    compare('player 1 started again from nothing', both, { mayLose: [1], told: { 1: 'restored' } });
    wallSleep(4000);
    next = Date.now();
    wait(4);
    compare('the host away for 4 seconds', both, { mayLose: both });
    tell(both, { end: true });
    wait(1);
    console.log(`${failed ? 'FAIL' : 'PASS'} match_machines: ${match.stats().frame} frames, ${failed} wrong`);
    return failed;
}

if (hosting) assert(host() === 0, 'every part of it');
else join();
bro.net.close();
