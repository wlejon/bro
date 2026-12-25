// What a WebSocket carries whatever its size: messages many times the socket's
// buffers arrive whole, in order and unmixed both ways, though both ends run
// on this one thread (so a send that waited for the other end would never
// end); one sent in fragments is one message; a close does not cut off what
// was sent before it; and a handler that throws does not stop the rest.

const wss = new WebSocketServer({ port: 0 });
const heard = { server: [], client: [] };
let there = null, closed = null;
wss.on('connection', (ws) => {
    there = ws;
    ws.binaryType = 'arraybuffer';
    ws.onmessage = ({ data }) => { heard.server.push(data); if (typeof data !== 'string') ws.send(data); };
    ws.onclose = (e) => { closed = e; };
});
const ws = new WebSocket('ws://127.0.0.1:' + wss.address().port + '/');
ws.binaryType = 'arraybuffer';
ws.onmessage = ({ data }) => { heard.client.push(data); };
assert(waitUntil(() => ws.readyState === 1 && there), 'they are connected');

const patterned = (n, by) => Uint8Array.from({ length: n }, (_, i) => (i * by + (i >>> 8)) & 255);
const same = (buffer, bytes) => { const a = new Uint8Array(buffer); return a.length === bytes.length && a.every((v, i) => v === bytes[i]); };

const big = patterned(6_000_000, 7), next = patterned(70_000, 13);
const t0 = Date.now();
ws.send(big);
assert(Date.now() - t0 < 1000, 'send does not wait for the other end');
assert(ws.bufferedAmount > 0, 'what the socket did not take is buffered: ' + ws.bufferedAmount);
ws.send('a word');
ws.send(next);
assert(waitUntil(() => heard.server.length === 3 && heard.client.length === 2), `all of it arrives: ${heard.server.length} there, ${heard.client.length} back`);
assert(same(heard.server[0], big) && heard.server[1] === 'a word' && same(heard.server[2], next), 'whole and in order there');
assert(same(heard.client[0], big) && same(heard.client[1], next), 'and back');
assert(ws.bufferedAmount === 0, 'nothing is left to send');

// One message in three frames from the server (opcode text, then continuations).
const frame = (first, text) => Uint8Array.from([first, text.length, ...[...text].map((c) => c.charCodeAt(0))]);
heard.client.length = 0;
for (const f of [frame(0x01, 'in '), frame(0x00, 'three '), frame(0x80, 'parts')]) there._socket.write(f);
assert(waitUntil(() => heard.client.length > 0), 'a message in fragments arrives');
assert(heard.client.length === 1 && heard.client[0] === 'in three parts', 'as one: ' + JSON.stringify(heard.client));

// A handler that throws.
let after = 0;
const reported = [];
const hear = (e) => { reported.push(e.message); e.preventDefault(); };
window.addEventListener('error', hear);
ws.addEventListener('message', () => { throw new Error('a handler fails'); });
ws.addEventListener('message', () => { after++; });
there.send('once more');
assert(waitUntil(() => after === 1), 'the handler after it still runs');
assert(reported.some((r) => r.includes('a handler fails')), 'and the window hears the error: ' + JSON.stringify(reported));

heard.server.length = 0;
ws.send(big);
ws.close(4001, 'done');
assert(waitUntil(() => closed), 'it closes');
window.removeEventListener('error', hear);
assert(heard.server.length === 1 && same(heard.server[0], big), 'after all that was sent had arrived');
assert(closed.code === 4001 && closed.reason === 'done', `with its code and reason: ${closed.code} ${closed.reason}`);
wss.close();
