// tests/engine/test_server_sockets.js: both ends of a socket in one server.
const wss = new WebSocketServer({ port: 0 }), back = [];
wss.on('connection', (s) => { s.binaryType = 'arraybuffer'; s.onmessage = ({ data }) => s.send(data); });
const ws = new WebSocket(`ws://127.0.0.1:${wss.address().port}/`);
ws.binaryType = 'arraybuffer';
ws.onopen = () => { ws.send('hello'); ws.send(new Uint8Array(3_000_000).fill(7)); };
ws.onmessage = ({ data }) => {
    back.push(typeof data === 'string' ? data : `${data.byteLength} bytes`);
    if (back.length < 2) return;
    console.log('SOCKETS back: ' + back.join(', '));
    bro.server.stop();
};
