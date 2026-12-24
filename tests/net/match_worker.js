// The other player of test_timeline_match_net.js: joins over UDP and plays until told.
import { makeArena, pressed } from "./match_arena.js";

let arena = null, match = null, timer = 0;
const events = [];

onmessage = ({ data: m }) => {
    if (m.join) {
        bro.net.onconnect = (conn) => {
            bro.net.setPeerSimulatedLoss(conn, 0.1, 10, 30);
            arena = makeArena();
            match = arena.tl.createMatch(arena.tick, {
                me: 1, hashEvery: 10,
                ondiverged: () => events.push('diverged'), onrestored: () => events.push('restored'),
            });
            timer = setInterval(() => match.step(pressed(1, match.stats().frame + 1)), 1000 / 60);
        };
        bro.net.connect('127.0.0.1', m.join);
    }
    if (m.bend) arena.bendAt(match.stats().frame + 5);
    if (m.at !== undefined) postMessage({ at: m.at, hash: match && match.hashAt(m.at), stats: match && match.stats(), events });
    if (m.end) { clearInterval(timer); match.close(); bro.net.close(); postMessage({ ended: true }); }
};
