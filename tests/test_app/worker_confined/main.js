// What a Worker finds in its realm and what it can reach, for
// tests/workers/test_worker_confined.js: run confined, and plain as the control.
import { twice } from './dep.js';

const attempt = async (f) => {
    try {
        return { ok: true, value: String(await f()).slice(0, 200) };
    } catch (e) {
        return { ok: false, error: String((e && e.message) || e) };
    }
};
const modules = (names) => Object.fromEntries(names.map((n) => [n, true]));

async function look({ outside, inside }) {
    const r = { twice: twice(21), tries: {} };
    // By the bare name, as compiled code binds it, not only as a property of self.
    r.bare = modules([
        typeof process !== 'undefined' && 'process', typeof require !== 'undefined' && 'require',
        typeof fetch !== 'undefined' && 'fetch', typeof WebSocket !== 'undefined' && 'WebSocket',
        typeof XMLHttpRequest !== 'undefined' && 'XMLHttpRequest', typeof Worker !== 'undefined' && 'Worker',
        typeof indexedDB !== 'undefined' && 'indexedDB', typeof VideoEncoder !== 'undefined' && 'VideoEncoder',
        typeof LMModel !== 'undefined' && 'LMModel', typeof GpuTensor !== 'undefined' && 'GpuTensor',
        typeof __bro !== 'undefined' && '__bro', typeof __host !== 'undefined' && '__host',
    ].filter(Boolean));
    r.globals = Object.getOwnPropertyNames(self).sort();
    r.bro = Object.keys(bro).sort();
    r.modules = typeof __brokit_modules === 'undefined' ? [] : Object.keys(__brokit_modules).sort();
    r.box = Mesh.box(1, 1, 1).vertexCount;
    r.world = typeof new bro.dynamics.World().step === 'function';

    const { tries } = r;
    tries.meshInside = await attempt(() => Mesh.loadOBJ(inside + '/box.obj').vertexCount);
    tries.importScriptsInside = await attempt(() => { importScripts(inside + '/plain.js'); return self.leaked; });
    delete self.leaked;
    tries.meshOutside = await attempt(() => Mesh.loadOBJ(outside + '/box.obj').vertexCount);
    tries.saveOutside = await attempt(() => Mesh.box(1, 1, 1).saveOBJ(outside + '/written.obj'));
    tries.saveInside = await attempt(() => Mesh.box(1, 1, 1).saveOBJ(inside + '/written.obj'));
    tries.importScriptsOutside = await attempt(() => { importScripts(outside + '/plain.js'); return self.leaked; });
    // (By a name made at run time: one written out that resolves nowhere is an error before any of this runs.)
    for (const [m, f] of [['fs', 'readFileSync'], ['process', 'exit'], ['child_process', 'spawn']]) {
        for (const spelt of [m, 'node:' + m]) tries['import ' + spelt] = await attempt(() => import(spelt).then((x) => typeof (x.default || x)[f]));
    }
    return r;
}

self.onmessage = (e) => look(e.data).then((r) => postMessage(r), (err) => postMessage({ failed: String((err && err.stack) || err) }));
postMessage('up');
