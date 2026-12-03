// Every event the host makes answers the whole Event surface. The page's
// Event is bronze's builtin, whose getters and methods refuse a receiver that
// is not a real event ("Illegal invocation"), so a host-made event that only
// looks like one breaks on whichever member it did not cover. Each source
// below hands a listener an event, and the listener touches every member.

const MEMBERS = ['type', 'target', 'currentTarget', 'srcElement', 'eventPhase', 'bubbles',
                 'cancelable', 'composed', 'defaultPrevented', 'isTrusted', 'timeStamp',
                 'cancelBubble', 'returnValue'];
const METHODS = ['composedPath', 'preventDefault', 'stopPropagation', 'stopImmediatePropagation'];

const seen = {};
function probe(name) {
    return (e) => {
        const bad = [];
        if (!(e instanceof Event)) bad.push('not instanceof Event');
        for (const m of MEMBERS) {
            try { void e[m]; } catch (err) { bad.push(m + ': ' + err.message); }
        }
        for (const m of METHODS) {
            try {
                if (typeof e[m] !== 'function') bad.push(m + ' is ' + typeof e[m]);
                else e[m]();
            } catch (err) { bad.push(m + '(): ' + err.message); }
        }
        seen[name] = bad;
        facts[name] = { path: e.composedPath(), isTrusted: e.isTrusted, target: e.target };
    };
}
const facts = {};

const root = document.getElementById('root');
root.innerHTML = '<button id="b" style="position:absolute;left:10px;top:10px;width:80px;height:40px">b</button>' +
                 '<input id="i" style="position:absolute;left:10px;top:80px;width:80px;height:20px">';
flush();
const b = document.getElementById('b');
const input = document.getElementById('i');

b.addEventListener('click', probe('click'));
b.addEventListener('mousedown', probe('mousedown'));
b.addEventListener('wheel', probe('wheel'));
input.addEventListener('focus', probe('focus'));
input.addEventListener('keydown', probe('keydown'));
b.addEventListener('synthetic', probe('dispatchEvent(Event)'));
b.addEventListener('custom', probe('dispatchEvent(CustomEvent)'));
window.addEventListener('storage', probe('storage'));
const mql = matchMedia('(min-width: 500px)');
mql.addEventListener('change', probe('matchMedia change'));

click(50, 30);
wheel(50, 30, 1);
input.focus();
keyDown('KeyA');
b.dispatchEvent(new Event('synthetic', { bubbles: true, cancelable: true }));
b.dispatchEvent(new CustomEvent('custom', { detail: 1 }));
localStorage.setItem('event_surface_probe', String(Date.now()));
localStorage.removeItem('event_surface_probe');
resize(innerWidth >= 500 ? 400 : 600, innerHeight);
advanceTime(16);
flush();

const expected = ['click', 'mousedown', 'wheel', 'focus', 'keydown', 'dispatchEvent(Event)',
                  'dispatchEvent(CustomEvent)', 'storage', 'matchMedia change'];
for (const name of expected) {
    assert(name in seen, name + ': the listener ran');
    if (name in seen) assert(seen[name].length === 0, name + ': ' + seen[name].join('; '));
}

// composedPath is the dispatch's path: the target out to the document and
// the window, for a native event and a page-dispatched one alike.
for (const name of ['click', 'dispatchEvent(Event)']) {
    const p = facts[name] ? facts[name].path : [];
    assert(p[0] === b, name + ': composedPath starts at the target');
    assert(p.includes(root) && p.includes(document.documentElement), name + ': composedPath has the ancestors');
    assert(p[p.length - 2] === document && p[p.length - 1] === window,
           name + ': composedPath ends document, window (' + p.length + ' entries)');
}
assert(facts['storage'] && facts['storage'].isTrusted === true, 'storage: isTrusted');
assert(facts['storage'] && facts['storage'].path.length === 1 && facts['storage'].path[0] === window,
       'storage: composedPath is [window]');
assert(facts['matchMedia change'] && facts['matchMedia change'].target === mql, 'matchMedia change: target is the list');
assert(mql instanceof EventTarget, 'a MediaQueryList is an EventTarget');

// onchange is a listener registered when first set: in order with the rest.
const order = [];
const mq2 = matchMedia('(min-width: 500px)');
mq2.addEventListener('change', () => order.push('first'));
mq2.onchange = () => order.push('onchange');
mq2.addListener(() => order.push('legacy'));
resize(innerWidth >= 500 ? 400 : 600, innerHeight);
advanceTime(16);
flush();
assert(order.join() === 'first,onchange,legacy', 'listener order: ' + order.join());
