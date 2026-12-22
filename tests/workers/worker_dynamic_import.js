// Companion module worker for test_worker_dynamic_import.js: imports by paths
// made up as it runs, and says what each gave.
import * as fixed from './worker_loader_dep.js';

const load = (dir, file) => import(`${dir}/${file}`);

self.onmessage = async ({ data }) => {
    const out = {};
    try {
        const m = await load('.', data.file);
        out.value = m.double(21);
        out.same = m.double === fixed.double;
        out.again = (await load('.', data.file)) === m;
    } catch (e) { out.failed = String(e && e.message); }
    try { await load('.', 'no_such_module.js'); out.missing = 'loaded'; } catch (e) { out.missing = String(e && e.message); }
    postMessage(out);
};
