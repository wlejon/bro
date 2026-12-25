// beforetoggle and toggle of <details> and <dialog>, details that share a name,
// and where focus goes when a dialog opens and closes.

const root = document.createElement('div');
document.body.appendChild(root);
const $ = (id) => document.getElementById(id);
let log = [];
const listen = (el, ...types) => types.forEach((t) => el.addEventListener(t, (e) => log.push(`${el.id} ${t}` + (e.oldState ? ` ${e.oldState}>${e.newState}` : ''))));
const settled = (want, what) => {
    waitUntil(() => log.length >= want.length);
    advanceTime(40);
    assert(log.join() === want.join(), `${what}: ${log.join()}`);
    log = [];
};

// ---- details: one event for what changed in a turn ---------------------------
root.innerHTML = '<details id=a></details><details id=b open></details>';
listen($('a'), 'toggle'); listen($('b'), 'toggle');
settled(['b toggle closed>open'], 'one parsed open');
$('a').open = true; $('a').open = true;
assert(log.length === 0, 'not at once');
settled(['a toggle closed>open'], 'opened');
$('a').open = false; $('a').setAttribute('open', '');
settled(['a toggle open>open'], 'closed and opened again');

// ---- a group: one open at a time ---------------------------------------------
root.innerHTML = '<details id=e0 name=g open></details><details id=e1 name=g></details><details id=e2 open name=g></details><details id=e3 name=h open></details>';
const open = () => ['e0', 'e1', 'e2', 'e3'].map((id) => +$(id).open).join('');
assert(open() === '1001', 'the first parsed stays: ' + open());
$('e1').open = true;
assert(open() === '0101', 'opening one closes the other: ' + open());
$('e3').name = 'g';
assert(open() === '0100', 'joining a group with one open closes it: ' + open());
const late = document.createElement('details');
late.name = 'g'; late.open = true;
root.appendChild(late);
assert(!late.open && $('e1').open, 'as does coming into the tree');

// ---- dialog ------------------------------------------------------------------
advanceTime(40);
root.innerHTML = `<button id=out>out</button><dialog id=d><button id=skip tabindex=-1>s</button><button id=in>i</button></dialog><dialog id=e>text</dialog>`;
flush();
const d = $('d');
log = [];
listen(d, 'beforetoggle', 'toggle', 'close');
$('out').focus();
for (const how of ['show', 'showModal']) {
    d[how]();
    assert(document.activeElement === $('in'), how + ' focuses what Tab would: ' + document.activeElement.id);
    settled(['d beforetoggle closed>open', 'd toggle closed>open'], how);
    d.close();
    assert(document.activeElement === $('out'), 'and close gives focus back');
    settled(['d beforetoggle open>closed', 'd toggle open>closed', 'd close'], 'close');
    d.addEventListener('beforetoggle', (e) => e.preventDefault(), { once: true });
    d[how]();
    assert(!d.open, how + ' can be prevented');
    settled(['d beforetoggle closed>open'], how + ' prevented');
}
d.show();
$('out').focus();
d.close();
assert(document.activeElement === $('out'), 'focus outside is left alone');
$('e').show();
assert(document.activeElement === $('e'), 'a dialog with nothing to focus takes it itself');
$('e').close();

// cancel is not asked for twice, and a document that is not shown has no modal.
let cancels = 0;
d.addEventListener('cancel', () => { cancels++; d.requestClose(); });
d.showModal();
d.requestClose('x');
assert(cancels === 1 && !d.open && d.returnValue === 'x', `one cancel: ${cancels}`);
const far = document.implementation.createHTMLDocument('');
const fd = far.createElement('dialog');
far.body.appendChild(fd);
let name = '';
try { fd.showModal(); } catch (e) { name = e.name; }
assert(name === 'InvalidStateError' && !fd.open, name);

// ---- a shadow tree that delegates its focus ------------------------------------
const host = document.createElement('div');
host.attachShadow({ mode: 'open', delegatesFocus: true }).innerHTML = '<p>x</p><button id=s1>1</button><button id=s2>2</button>';
root.appendChild(host);
host.focus();
assert(document.activeElement === host && host.shadowRoot.activeElement.id === 's1', 'the first in it');
host.shadowRoot.getElementById('s2').focus();
host.focus();
assert(host.shadowRoot.activeElement.id === 's2', 'which stays where it is inside');

root.remove();
console.log('toggle events: OK');
