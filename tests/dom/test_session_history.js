// history: states are clones, back() goes through the page and its frames together, and a frame's earlier page loads again.
const start = history.length;
let refused = null;
try { history.pushState({ f() {} }, '', '?no'); } catch (e) { refused = e; }
assert(refused && refused.name === 'DataCloneError' && history.length === start && location.search === '', 'uncloneable: ' + refused);
const given = { n: 1, at: new Date(5) };
history.replaceState(given, '');
given.n = 2;
assert(history.state !== given && history.state.n === 1 && history.state.at.getTime() === 5, 'the state is a clone');
assert(history.state === history.state, 'and one object');

const heard = [];
addEventListener('popstate', (e) => heard.push('popstate ' + JSON.stringify(e.state && e.state.n)));
addEventListener('hashchange', () => heard.push('hashchange'));
location.hash = 'a';
assert(heard.join() === 'popstate null', 'popstate at once: ' + heard);
assert(waitUntil(() => heard.length === 2) && heard[1] === 'hashchange', 'hashchange after it');
history.back();
assert(location.hash === '#a', 'back() is not at once');
assert(waitUntil(() => heard.length === 4) && heard.slice(2).join() === 'popstate 1,hashchange' && location.hash === '', 'back: ' + heard);

history.scrollRestoration = 'manual';
history.scrollRestoration = 'nonsense';
assert(history.scrollRestoration === 'manual', 'scrollRestoration');
history.scrollRestoration = 'auto';

// A frame's entries are steps of the same history.
const f = document.createElement('iframe');
f.src = 'location_child';
document.body.append(f);
assert(waitUntil(() => f.contentWindow && f.contentWindow.__initial), 'the frame loads');
const before = history.length;
f.contentWindow.history.pushState({ n: 7 }, '', '?in');
history.pushState({ n: 8 }, '', '?out');
assert(history.length === f.contentWindow.history.length, 'one length');
heard.length = 0;
history.back();
assert(waitUntil(() => location.search === '') && f.contentWindow.location.search === '?in', 'the page goes back first');
history.back();
assert(waitUntil(() => f.contentWindow.location.search === ''), 'then the frame');
assert(heard.length === 1, 'with nothing heard in the page: ' + heard);
history.go(100);
history.forward();
assert(waitUntil(() => f.contentWindow.history.state && f.contentWindow.history.state.n === 7), 'forward in the frame');

// Another page in the frame, and back to the one before with its state.
const length = history.length;
f.contentWindow.location.href = 'sub/page.html';
assert(waitUntil(() => f.contentWindow && f.contentWindow.__page), 'the frame shows another page');
assert(f.contentWindow.history.state === null && history.length <= length, 'in the place of the step ahead: ' + history.length);
history.back();
assert(waitUntil(() => f.contentWindow && f.contentWindow.__initial && f.contentWindow.history.state), 'back loads the page before');
assert(f.contentWindow.history.state.n === 7 && f.contentWindow.location.search === '?in', 'with its state and URL');
f.remove();
flush();
assert(history.length <= before, 'the frame takes its steps with it');
console.log('session history ok');
