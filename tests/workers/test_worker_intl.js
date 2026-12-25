// Intl in a Worker is the page's: the same members, and the same answers.
const asked = {
    members: `Object.getOwnPropertyNames(Intl).sort().join()`,
    tag: `Object.prototype.toString.call(Intl)`,
    graphemes: `[...new Intl.Segmenter('en').segment('e\\u0301\\u{1F468}\\u200D\\u{1F469}!')].map(s => s.index).join()`,
    words: `[...new Intl.Segmenter('en', { granularity: 'word' }).segment("It's 3.5 km, no?")].filter(w => w.isWordLike).map(w => w.segment).join('|')`,
    sentences: `[...new Intl.Segmenter('en', { granularity: 'sentence' }).segment('One. Two? Three')].length`,
    sameEachTime: `Intl.Segmenter === Intl.Segmenter`,
    money: `new Intl.NumberFormat('en-US', { style: 'currency', currency: 'USD' }).format(1234.5)`,
    plural: `new Intl.PluralRules('en').select(1)`,
    list: `new Intl.ListFormat('en').format(['a', 'b', 'c'])`,
    relative: `new Intl.RelativeTimeFormat('en').format(-2, 'day')`,
    locale: `new Intl.Locale('zh').maximize().baseName`,
    number: `(1234.5).toLocaleString('de-DE')`,
    date: `new Date(0).toLocaleDateString('en-US', { timeZone: 'UTC', dateStyle: 'long' })`,
    compare: `['z', 'a', 'B'].sort((a, b) => a.localeCompare(b)).join()`,
};
let there = null;
const worker = new Worker('../workers/worker_intl.js', { name: JSON.stringify(asked) });
worker.onmessage = e => { there = e.data; };
assert(waitUntil(() => there !== null), 'the worker answers');
worker.terminate();
for (const [name, source] of Object.entries(asked)) {
    const here = String((0, eval)(source));
    assert(there[name] === here, `${name}: ${there[name]} in a worker, ${here} on the page`);
}
assert(there.words === "It's|3.5|km|no" && there.graphemes === '0,2,7', 'and they are right: ' + there.words + ' ' + there.graphemes);
console.log('PASS');
