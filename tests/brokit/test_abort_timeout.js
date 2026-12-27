// AbortSignal.timeout is a timer like any other: the page goes on while it
// waits. It used to stop the page until its time had come.

const near = performance.now(), wall = Date.now();
const long = AbortSignal.timeout(20000), ever = AbortSignal.timeout(1e12), short = AbortSignal.timeout(80);
let why = null;
short.addEventListener('abort', () => { why = short.reason; });
await new Promise((ok) => setTimeout(ok, 40));
assert(!short.aborted, 'not before its time');
assert(waitUntil(() => short.aborted, 5000), 'the short one ends');
assert(why && why.name === 'TimeoutError', 'with a TimeoutError: ' + why);
assert(performance.now() - near >= 80, 'on the page\'s own clock');
assert(!long.aborted && !ever.aborted, 'the others go on');
assert(Date.now() - wall < 10000, 'and nothing waited for them: ' + (Date.now() - wall) + ' ms');

const http = require('http');
const server = http.createServer((req, res) => { if (req.url === '/now') res.end('here'); });
await new Promise((ok) => server.listen(0, '127.0.0.1', ok));
const url = 'http://127.0.0.1:' + server.address().port;
assert(await (await fetch(url + '/now', { signal: AbortSignal.timeout(20000) })).text() === 'here', 'an answer in time');
let error = null;
try { await fetch(url + '/never', { signal: AbortSignal.timeout(100) }); } catch (e) { error = e; }
assert(error && error.name === 'TimeoutError', 'and one that is not: ' + error);
server.close();
server.closeAllConnections?.();
