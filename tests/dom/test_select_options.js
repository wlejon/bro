// A select as a list of its options and a form as a list of its controls:
// indices, names, add, remove and length.
document.body.innerHTML =
    '<form id=f><input name=email id=mail><input type=radio name=r value=1><input type=radio name=r value=2>' +
    '<select id=s name=pick><option value=a>A<option value=b id=bee>B<option value=c>C</select></form>';
const f = document.getElementById('f'), s = document.getElementById('s');
const values = () => [...s.options].map((o) => o.value).join();
const thrown = (fn) => { try { fn(); } catch (e) { return e.name; } return 'nothing'; };
const option = (value) => new Option(value, value);

// --- select ---------------------------------------------------------------
assert(s instanceof HTMLSelectElement && s.type === 'select-one' && s.length === 3, 'a select of three');
assert(s[1] === s.options[1] && s[3] === undefined && 1 in s, 'by index');
assert(s.options === s.options && s.selectedOptions === s.selectedOptions, 'the same lists every time');
assert(s.item(2).value === 'c' && s.item(9) === null, 'item');
assert(s.namedItem('bee') === s[1] && s.options.bee === s[1], 'by id');

s.add(option('d'));
s.add(option('z'), 0);
s.add(option('y'), s[1]);
assert(values() === 'z,y,a,b,c,d', 'add: ' + values());
assert(thrown(() => s.add(document.createElement('p'))) === 'TypeError', 'only options');
assert(thrown(() => s.add(option('q'), document.body)) === 'NotFoundError', 'before what is in the select');
s.remove(0); s.options.remove(0); s.remove(99); s.remove(-1);
assert(values() === 'a,b,c,d', 'remove: ' + values());

s[0] = option('first'); s[5] = option('sixth');
assert(values() === 'first,b,c,d,,sixth', 'set by index: ' + values());
s[4] = null; s.options[3] = null;
assert(values() === 'first,b,c,sixth', 'null takes one out: ' + values());
s.length = 2; assert(values() === 'first,b', 'length cuts: ' + values());
s.options.length = 4; assert(s.length === 4, 'and fills');
s.options.selectedIndex = 1; assert(s.value === 'b' && s.selectedOptions[0] === s[1], 'options.selectedIndex');
const parent = s.parentNode;
s.remove(); assert(!s.isConnected, 'remove() takes the select out');
parent.append(s);

// --- form -----------------------------------------------------------------
assert(f instanceof HTMLFormElement && f.length === 4 && f.elements === f.elements, 'four controls');
assert(f[0] === f.elements[0] && f[9] === undefined, 'by index');
assert(f.email === f[0] && f.mail === f[0] && f.pick === s, 'by name and id');
assert(f.r.length === 2 && f.r[1].value === '2', 'a list for several of a name');
assert(f.nothing === undefined && !('nothing' in f) && 'email' in f, 'in');
const email = f[0];
email.name = 'post'; assert(f.email === email && f.post === email, 'a past name still finds it');
email.remove(); assert(f.email === undefined, 'until it leaves the form');
assert(Object.getOwnPropertyNames(f).slice(0, 3).join() === '0,1,2', Object.getOwnPropertyNames(f).join());
f.extra = 5; assert(f.extra === 5, 'and it is an object like any');
assert(document.querySelector('form') === f && s.form === f && getComputedStyle(f).display === 'block', 'the same element');
console.log('select options ok');
