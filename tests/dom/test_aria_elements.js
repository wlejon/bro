// The aria* properties that name elements (ariaActiveDescendantElement and the
// aria*Elements lists): by the attribute's ids, and as script set them.

const box = document.createElement('div');
box.innerHTML = '<p id=a></p><p id=b></p><p id=c></p><input id=i aria-labelledby=" b  none a ">';
document.body.appendChild(box);
const [a, b, c, i] = ['a', 'b', 'c', 'i'].map((id) => document.getElementById(id));
const same = (list, want) => Array.isArray(list) && list.length === want.length && list.every((e, n) => e === want[n]);
const threw = (fn) => { try { fn(); } catch (e) { return e.name; } return null; };

// ---- by id --------------------------------------------------------------------
assert(same(i.ariaLabelledByElements, [b, a]), 'ids in order, without the one that names nothing');
assert(i.ariaLabelledByElements === i.ariaLabelledByElements, 'the same array while nothing changes');
assert(Object.isFrozen(i.ariaLabelledByElements), 'which is frozen');
assert(i.ariaOwnsElements === null, 'null without the attribute');
i.setAttribute('aria-owns', ' ');
assert(same(i.ariaOwnsElements, []), 'empty for an attribute with no ids');

// ---- set by script --------------------------------------------------------------
i.ariaDescribedByElements = [c, a];
assert(i.getAttribute('aria-describedby') === '' && same(i.ariaDescribedByElements, [c, a]), 'set');
const before = i.ariaDescribedByElements;
c.remove();
assert(same(i.ariaDescribedByElements, [a]), 'one out of the tree is not shown');
box.appendChild(c);
assert(same(i.ariaDescribedByElements, [c, a]) && same(before, [c, a]), 'and is again when back');
i.ariaDescribedByElements = new Set([b]);
assert(same(i.ariaDescribedByElements, [b]), 'from any iterable');
i.setAttribute('aria-describedby', 'a');
assert(same(i.ariaDescribedByElements, [a]), 'ids written after take its place');
i.ariaDescribedByElements = null;
assert(!i.hasAttribute('aria-describedby') && i.ariaDescribedByElements === null, 'null removes it');

i.ariaActiveDescendantElement = b;
b.id = 'renamed';
assert(i.ariaActiveDescendantElement === b, 'a new id does not lose it');

// ---- shadow trees ----------------------------------------------------------------
const host = document.createElement('div');
box.appendChild(host);
const inner = host.attachShadow({ mode: 'open' }).appendChild(document.createElement('p'));
i.ariaControlsElements = [inner, a];
assert(same(i.ariaControlsElements, [a]), 'not into a shadow tree');
inner.ariaControlsElements = [a];
assert(same(inner.ariaControlsElements, [a]), 'but out of one');

// ---- another document ---------------------------------------------------------------
const other = document.implementation.createHTMLDocument('');
const pair = other.body.appendChild(other.createElement('div'));
const child = pair.appendChild(other.createElement('span'));
pair.ariaActiveDescendantElement = child;
box.appendChild(document.adoptNode(pair));
assert(pair.ariaActiveDescendantElement === child, 'kept when the two are adopted');

// ---- wrong types ---------------------------------------------------------------------
for (const v of ['a', 1, a, [1], [null]])
    assert(threw(() => { i.ariaFlowToElements = v; }) === 'TypeError', 'a list of Elements only: ' + String(v));
assert(threw(() => { i.ariaActiveDescendantElement = [a]; }) === 'TypeError', 'an Element only');
assert(!i.hasAttribute('aria-flowto'), 'a refused value changes nothing');

console.log('aria elements OK');
