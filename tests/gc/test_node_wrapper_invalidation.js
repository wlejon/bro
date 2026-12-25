// A text or comment node that JavaScript holds outlives its removal from the
// tree: as on the web it keeps its data, takes writes and can be put back,
// however much the heap is churned after it was taken out.

const root = document.getElementById('root');

// ---------------------------------------------------------------------------
// Text nodes taken out by replaceChildren() while JS holds them
// ---------------------------------------------------------------------------
const texts = [];
const divs = [];
for (let i = 0; i < 200; i++) {
    const d = document.createElement('div');
    d.textContent = 'payload-payload-payload-payload-' + i;
    root.appendChild(d);
    divs.push(d);
    texts.push(d.childNodes[0]);
}
flush();

assert(texts.length === 200, 'held 200 text nodes');
assert(texts[0].data === 'payload-payload-payload-payload-0', 'text data readable in the tree');
assert(texts[0].parentNode === divs[0], 'text has a parent in the tree');

for (const d of divs) d.replaceChildren();
flush();
flush();

// Nodes nobody holds are freed here and their memory reused.
for (let round = 0; round < 20; round++) {
    const tmp = [];
    for (let i = 0; i < 200; i++) {
        const d = document.createElement('div');
        d.textContent = 'churn-churn-churn-churn-churn-c' + i;
        root.appendChild(d);
        tmp.push(d);
    }
    flush();
    for (const d of tmp) d.replaceChildren();
    flush();
}
flush();

for (let i = 0; i < texts.length; i++) {
    const t = texts[i];
    const was = 'payload-payload-payload-payload-' + i;
    assert(t.data === was && t.length === was.length, 'node ' + i + ' kept its data (' + t.data + ')');
    assert(t.parentNode === null, 'node ' + i + ' has no parent');
    assert(t.nextSibling === null && t.previousSibling === null, 'node ' + i + ' has no siblings');
    t.data = 'written';
    t.appendData('-more');
    t.deleteData(0, 5);
    assert(t.data === 'en-more', 'node ' + i + ' takes writes (' + t.data + ')');
    assert(t.substringData(0, 2) === 'en', 'node ' + i + ' answers substringData');
}
assert(texts[0].nodeType === 3, 'a held text node reports nodeType 3');

divs[0].appendChild(texts[0]);
flush();
assert(divs[0].childNodes[0] === texts[0] && divs[0].textContent === 'en-more', 'a held node goes back in');

// ---------------------------------------------------------------------------
// Comment nodes take the same path
// ---------------------------------------------------------------------------
const host = document.createElement('div');
root.appendChild(host);
const comment = document.createComment('a comment with enough bytes to heap-allocate');
host.appendChild(comment);
flush();

host.replaceChildren();
flush();
flush();
assert(comment.data === 'a comment with enough bytes to heap-allocate', 'a held comment kept its data');
assert(comment.parentNode === null, 'a removed comment has no parent');

// ---------------------------------------------------------------------------
// A node still in the tree is untouched by the frees around it
// ---------------------------------------------------------------------------
const survivor = document.createElement('div');
survivor.textContent = 'still here';
root.appendChild(survivor);
flush();
const st = survivor.childNodes[0];
assert(st.data === 'still here', 'live text node still readable');
st.data = 'updated';
flush();
assert(st.data === 'updated', 'live text node still writable');
assert(survivor.textContent === 'updated', 'write reached the DOM');
assert(survivor.childNodes[0] === st, 'wrapper identity is still cached');

console.log('node wrapper invalidation: OK');
