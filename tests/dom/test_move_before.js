// moveBefore moves a node within its tree without resetting it: focus stays,
// a custom element hears connectedMoveCallback, and a move out of the tree is
// refused. reportError makes the report an uncaught throw makes.
const a = document.createElement('div');
const b = document.createElement('div');
document.body.append(a, b);
const input = document.createElement('input');
const text = document.createTextNode('t');
a.append(input, text);
input.focus();
assert(document.activeElement === input, 'focused before the move');

assert(b.moveBefore(input, null) === undefined, 'returns undefined');
assert(input.parentNode === b, 'moved to b');
assert(document.activeElement === input, 'still focused after the move');

b.moveBefore(text, input);
assert(b.firstChild === text && text.nextSibling === input, 'text moved before the input');
b.moveBefore(input, input);
assert(b.lastChild === input && b.childNodes.length === 2, 'before itself stays where it is');

function nameOf(fn) {
    try { fn(); } catch (e) { return e.name; }
    return 'none';
}
assert(nameOf(() => b.moveBefore(document.createElement('p'), null)) === 'HierarchyRequestError', 'a detached node');
assert(nameOf(() => input.moveBefore(b, null)) === 'HierarchyRequestError', 'an ancestor');
assert(nameOf(() => a.moveBefore(input, text)) === 'NotFoundError', 'a reference that is no child');
assert(nameOf(() => a.moveBefore(null, null)) === 'TypeError', 'no node');
assert(input.parentNode === b, 'a refused move changes nothing');

const log = [];
customElements.define('x-moves', class extends HTMLElement {
    connectedCallback() { log.push('in'); }
    disconnectedCallback() { log.push('out'); }
    connectedMoveCallback() { log.push('move'); }
});
customElements.define('x-stays', class extends HTMLElement {
    connectedCallback() { log.push('in'); }
    disconnectedCallback() { log.push('out'); }
});
const moves = document.createElement('x-moves');
const stays = document.createElement('x-stays');
a.append(moves, stays);
log.length = 0;
b.moveBefore(moves, null);
b.moveBefore(stays, null);
assert(log.join() === 'move,out,in', 'callbacks: ' + log.join());

// A shadow root and the document take a move as an element does.
const host = document.createElement('div');
a.append(host);
const shadow = host.attachShadow({ mode: 'open' });
const first = document.createElement('input');
const second = document.createElement('p');
shadow.append(first, second);
shadow.moveBefore(second, first);
assert(shadow.firstChild === second && second.nextSibling === first, 'moved inside a shadow root');
assert(nameOf(() => shadow.moveBefore(host, null)) === 'HierarchyRequestError', 'the host into its own root');

const note = document.createComment('note');
document.body.append(note);
document.moveBefore(note, document.documentElement);
assert([...document.childNodes].indexOf(note) === [...document.childNodes].indexOf(document.documentElement) - 1,
    'a comment moved before the document element');
assert(nameOf(() => document.moveBefore(text, null)) === 'HierarchyRequestError', 'text into the document');
note.remove();

const seen = [];
const onError = (e) => { seen.push(e.error); e.preventDefault(); };
window.addEventListener('error', onError);
const err = new Error('in hand');
reportError(err);
window.removeEventListener('error', onError);
assert(seen.length === 1 && seen[0] === err, 'reportError dispatches an error event');

input.value = { toString() { return 'from an object'; } };
assert(input.value === 'from an object', 'an object given to value is its string');
input.value = null;
assert(input.value === '', 'null clears');

a.remove();
b.remove();
console.log('test_move_before: OK');
