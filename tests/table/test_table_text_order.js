// Two text columns compared row by row go by their strings. A dict column
// holds ids in order of arrival, and the compiled filter must not order those.

const q = bro.table;
const rows = [
    { i: 0, due: '2026-01-02', done: '2026-01-03' },
    { i: 1, due: '2026-01-05', done: '2026-01-04' },
    { i: 2, due: '2026-01-06', done: '2026-01-06' },
    { i: 3, due: '2026-01-07', done: null },
    { i: 4, due: '2026-02-01', done: '2026-01-31' },
    { i: 5, due: '2026-01-07', done: '2026-01-09' },
];

for (const type of ['dict', 'string']) {
    const t = q.create({ i: 'i32', due: type, done: type });
    t.insertMany(rows);
    const kept = (expr) => t.query().where(expr).toArray().map((r) => r.i).join();
    const due = q.col('due'), done = q.col('done');
    const gt = kept(q.gt(done, due)), lt = kept(q.lt(done, due)), eq = kept(q.eq(done, due));
    assert(gt === '0,5', type + ' done > due: ' + gt);
    assert(lt.replace(/^3,|,3\b/, '') === '1,4', type + ' done < due: ' + lt);
    assert(eq === '2', type + ' done = due: ' + eq);
    // Beside a filter that does compile.
    const both = kept(q.and(q.gt(q.col('i'), 0), q.gt(done, due)));
    assert(both === '5', type + ' with a number filter: ' + both);
}

// icontains finds either case; contains only the one given.
for (const type of ['dict', 'string']) {
    const t = q.create({ i: 'i32', s: type });
    t.insertMany(['Fix the pen', 'prefix', 'FIXED', 'feature', null, 'Éfix'].map((s, i) => ({ i, s })));
    const kept = (expr) => t.query().where(expr).toArray().map((r) => r.i).join();
    assert(kept(q.contains('s', 'fix')) === '1,5', type + ' contains: ' + kept(q.contains('s', 'fix')));
    assert(kept(q.icontains('s', 'fIx')) === '0,1,2,5', type + ' icontains: ' + kept(q.icontains('s', 'fIx')));
    assert(kept(q.col('s').icontains('THE PEN')) === '0', type + ' as a method');
    assert(kept(q.icontains('s', '')) === '0,1,2,3,5', type + ' nothing is in every text');
}
console.log('table text order passed');
