// Reading a list of children by index, or walking it by sibling, takes the
// same time at each step however long the list is, and gives what is there
// after every kind of change.

const root = document.getElementById('root');
const box = document.createElement('div');
root.append(box);
const names = (list) => Array.from(list, (e) => e.id || e.nodeName).join();
const forward = (p) => { const l = []; for (let e = p.firstElementChild; e; e = e.nextElementSibling) l.push(e.id); return l.join(); };
const back = (p) => { const l = []; for (let e = p.lastElementChild; e; e = e.previousElementSibling) l.unshift(e.id); return l.join(); };
const nodes = (p) => { const l = []; for (let e = p.firstChild; e; e = e.nextSibling) l.push(e); return l; };
const same = (p, want) => {
    assert(names(kids) === want && kids.length === (want ? want.split(',').length : 0), `children: ${names(kids)}, wanted ${want}`);
    assert(forward(p) === want && back(p) === want, `siblings: ${forward(p)} and ${back(p)}, wanted ${want}`);
    assert(p.childElementCount === kids.length, 'childElementCount');
    const all = nodes(p); assert(all.length === p.childNodes.length && all.every((n, i) => n === p.childNodes[i]), 'nextSibling goes over childNodes');
};

box.innerHTML = 'a<i id="a"></i> <i id="b"></i><!-- c --><i id="c"></i>';
const kids = box.children;                       // one live list through all of it
same(box, 'a,b,c');
const [a, b, c] = kids;
b.remove(); same(box, 'a,c');
assert(b.nextElementSibling === null && b.previousSibling === null, 'one taken out has no siblings');
box.insertBefore(b, a); same(box, 'b,a,c');
box.append(b); same(box, 'a,c,b');
a.replaceWith('text'); same(box, 'c,b');         // as many nodes as before, one element fewer
c.before(a); same(box, 'a,c,b');
box.replaceChildren(c, 'x', a); same(box, 'c,a');
box.textContent = 'only text'; same(box, '');
box.innerHTML = '<i id="p"></i><i id="q"></i>'; same(box, 'p,q');
box.insertAdjacentHTML('afterbegin', '<i id="o"></i>'); same(box, 'o,p,q');
assert(kids.q === box.lastElementChild && kids.item(1).id === 'p' && kids[3] === undefined, 'by name, by item, past the end');
while (kids.length) kids[0].remove();
same(box, '');

// The same in a tree of its own, and in a fragment.
const lone = document.createElement('div'), piece = document.createDocumentFragment();
for (const p of [lone, piece]) { p.append(a, 'x', b); assert(a.nextElementSibling === b && b.previousElementSibling === a && p.children.length === 2, 'out of the document'); b.remove(); assert(p.children.length === 1 && !a.nextElementSibling, 'and after a change'); a.remove(); }

// Four times the children take about four times as long, not sixteen.
const cost = (n) => {
    box.innerHTML = '<i></i>'.repeat(n); const list = box.children; let best = Infinity;
    for (let k = 0; k < 5; k++) {
        const t = perf.threadCpuMs();
        let seen = 0; for (let i = 0; i < list.length; i++) if (list[i].title === '') seen++;
        for (let e = box.firstElementChild; e; e = e.nextElementSibling) seen++;
        for (let e = box.lastChild; e; e = e.previousSibling) seen++;
        assert(seen === n * 3, 'all seen'); best = Math.min(best, perf.threadCpuMs() - t);
    }
    return best;
};
cost(1000);
const few = cost(5000), many = cost(20000);
assert(many < few * 9, `5,000 children ${few.toFixed(1)} ms, 20,000 ${many.toFixed(1)} ms`);
box.remove();
console.log(`long lists ok: ${few.toFixed(1)} and ${many.toFixed(1)} ms`);
