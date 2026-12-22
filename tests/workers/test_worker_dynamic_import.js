// import() in a worker of a path built at run time: it loads the module as the
// page's does, gives the instance the worker already imported by name, and
// rejects for a file that is not there.
let got = null, err = null;
const w = new Worker('../workers/worker_dynamic_import.js', { type: 'module' });
w.onmessage = (e) => { got = e.data; };
w.onerror = (e) => { err = e.message || String(e); };
w.postMessage({ file: 'worker_loader_dep.js' });
const deadline = Date.now() + 15000;
while (got === null && err === null && Date.now() < deadline) { advanceTime(1); wallSleep(2); }
w.terminate();

assert(err === null, 'the worker ran without error: ' + err);
assert(got && got.failed === undefined, 'import() of a built path loaded: ' + JSON.stringify(got));
assert(got.value === 42, 'its export answers: ' + got.value);
assert(got.same === true, 'it is the instance the worker imported by name');
assert(got.again === true, 'a second import() gives the same namespace');
assert(/no_such_module\.js/.test(got.missing), 'a missing file rejects and is named: ' + got.missing);
