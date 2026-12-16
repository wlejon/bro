// process.exit() leaves without the engine's shutdown: exit() runs the static
// destructors with the engine still up. That aborted every app. The script
// watchdog's thread was still joinable (std::terminate), and a document
// DOMParser holds in a namespace-scope static was destroyed after the
// live-document registry's mutex (a lock of a destroyed mutex throws).
//
// The assertion is the exit status: 0 here, 134 on either abort.

const doc = new DOMParser().parseFromString('<p>kept until exit</p>', 'text/html');
assert(doc.querySelector('p').textContent === 'kept until exit', 'parsed document');
flush();
process.exit(0);
