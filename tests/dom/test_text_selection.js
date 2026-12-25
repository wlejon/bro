// The selection API of text controls: directions, the types without one, the
// `select` event and the cursor after `value =`.
const threw = (f) => { try { f(); return ''; } catch (e) { return e.name; } };
const make = (tag, props) => Object.assign(document.createElement(tag), props);
const at = (el) => [el.selectionStart, el.selectionEnd, el.selectionDirection].join();

const t = make('input', { value: 'abcdef' });
assert(at(t) === '6,6,none', 'after a value is set the cursor is at its end: ' + at(t));
document.body.append(t); flush();
t.setSelectionRange(1, 4, 'backward');
assert(at(t) === '1,4,backward', 'backward: ' + at(t));
t.selectionEnd = 5; assert(at(t) === '1,5,backward', 'an end keeps the direction: ' + at(t));
t.selectionDirection = 'forward'; assert(at(t) === '1,5,forward', 'forward: ' + at(t));
t.selectionDirection = 'Backward'; assert(at(t) === '1,5,none', 'a word that is none: ' + at(t));
t.setSelectionRange(5, 2); assert(at(t) === '2,2,none', 'a start after the end: ' + at(t));
t.selectionStart = 4; assert(at(t) === '4,4,none', 'a start moves the end along: ' + at(t));
t.setSelectionRange(0, -1); assert(at(t) === '0,6,none', '-1 is past the end: ' + at(t));

const n = make('input', { type: 'number', value: '12' });
assert(n.selectionStart === null && n.selectionEnd === null && n.selectionDirection === null, 'a number has none');
assert(threw(() => { n.selectionStart = 0; }) === 'InvalidStateError' && threw(() => n.setSelectionRange(0, 1)) === 'InvalidStateError' &&
    threw(() => n.setRangeText('x')) === 'InvalidStateError', 'and takes none');
assert(threw(() => n.select()) === '' && threw(() => make('input', { type: 'checkbox' }).select()) === '', 'select() is quiet');
assert(threw(() => t.setRangeText()) === 'TypeError' && threw(() => t.setRangeText('x', 1)) === 'TypeError', 'arguments');
assert(!('setSelectionRange' in document.createElement('div')) && !('form' in document.createElement('progress')), 'on their own interfaces');

let selects = 0;
const area = make('textarea', { value: 'some text' });
document.body.append(area); flush(); advanceTime(20); flush();
area.addEventListener('select', (e) => { selects += e.isTrusted && e.bubbles && !e.cancelable ? 1 : 100; });
area.select();
assert(selects === 0, 'not at once');
assert(waitUntil(() => selects === 1), 'one select event');
area.select(); area.setSelectionRange(0, 9);
advanceTime(50); flush();
assert(selects === 1, 'none for what changes nothing: ' + selects);
assert(area.type === 'textarea' && area.textLength === 9, 'textarea members');
console.log('text selection ok');
