// One program run by the page and by many workers at once, each thread with its
// objects' shapes made in another order: the code built for what one thread
// has seen must be right for every other that runs it.
const src = `
function run(k) {
  if (k & 1) { const pre = { b: 1 }; pre.a = 2; pre.c = 3; } else { const pre = { c: 1, a: 1 }; pre.b = 3; }
  class V { constructor(x, y) { this.x = x; this.y = y; } add(o) { return new V(this.x + o.x, this.y + o.y); } get len() { return this.x * this.x + this.y * this.y; } }
  class W extends V { constructor(x, y, z) { super(x, y); this.z = z; } get len() { return super.len + this.z * this.z; } }
  const list = []; for (let i = 0; i < 500; i++) list.push(i % 3 ? new V(i, 1) : new W(i, 2, k));
  let s = 0;
  for (let r = 0; r < 300; r++) for (let i = 0; i < list.length; i++) { const v = list[i]; s += v.len; s %= 1e9; if (!(i & 63)) list[i] = i % 3 ? v.add(list[1]) : v; }
  const o = { a: 1, b: 2, c: 3 }, keys = ['a', 'b', 'c'];
  for (let i = 0; i < 300000; i++) { const key = keys[i % 3]; o[key] = (o[key] * 3 + i) % 1000003; }
  const f = new Float64Array(1000); for (let r = 0; r < 200; r++) for (let i = 1; i < 999; i++) f[i] = f[i - 1] * 0.5 + f[i + 1] * 0.25 + i;
  let t = ''; for (let i = 0; i < 20000; i++) { const q = { i, n: 'v' + (i % 7) }; if (q.i % 5000 === 0) t += q.n; }
  return [s, o.a, o.b, o.c, f[500], t].join();
}`;
(0, eval)(src + 'globalThis.__run = run;');
const url = URL.createObjectURL(new Blob([src + 'onmessage = e => { const r = []; for (let i = 0; i < 4; i++) r.push(run(e.data)); postMessage([e.data, r]); };']));
const wrong = [];
for (let round = 0; round < 3; round++) {
    const workers = [];
    let answered = 0;
    for (let k = 0; k < 8; k++) {
        const w = new Worker(url);
        workers.push(w);
        const want = __run(k);
        w.onmessage = (e) => {
            answered++;
            for (const got of e.data[1]) if (got !== want) wrong.push({ k, got, want });
        };
        w.onerror = (e) => { answered++; wrong.push({ k, error: e.message }); };
        w.postMessage(k);
    }
    assert(waitUntil(() => answered === workers.length, 60000), 'the workers answer, got ' + answered);
    for (const w of workers) w.terminate();
}
assert(wrong.length === 0, 'a worker disagrees with the page: ' + JSON.stringify(wrong[0]));
console.log('PASS: shared specialized code');
