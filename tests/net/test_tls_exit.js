// A program that has opened a TLS connection ends.
//
// Regression: what a thread's TLS connections share was closed as the process
// ended, and waited there for a thread that looked up names, which Windows had
// ended already. The script finished and the process stayed. That this test
// ends is what it checks.

const tls = require('tls');
let refused = null;
const socket = tls.connect({ host: 'no-such-host.invalid', port: 993 });
socket.on('error', (e) => { refused = e; });
assert(waitUntil(() => refused, 20000), 'a host there is not is refused');
