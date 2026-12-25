// navigation: the navigate event for links, location, history and its own methods, intercept(), entries and states.
const heard = [];
let answer = null;
navigation.addEventListener('navigate', (e) => {
    heard.push(e.navigationType + (e.hashChange ? '#' : ''));
    if (answer) answer(e);
});
for (const type of ['currententrychange', 'navigatesuccess', 'navigateerror']) navigation.addEventListener(type, () => heard.push(type));
const settled = (promise) => {
    let how = null;
    promise.then((v) => { how = { value: v }; }, (e) => { how = { error: e }; });
    assert(waitUntil(() => how), 'settles');
    return how;
};
const start = navigation.currentEntry, startUrl = location.href;
assert(navigation instanceof Navigation && start.url === startUrl && start.index === 0 && !navigation.canGoBack, 'one entry');

location.hash = 'one';
assert(waitUntil(() => heard.length === 3) && heard.join() === 'push#,currententrychange,navigatesuccess', 'a fragment: ' + heard);
assert(navigation.entries().length === 2 && navigation.canGoBack && navigation.currentEntry.url.endsWith('#one'), 'an entry of its own');

// Intercepted: the URL changes, nothing loads, and it is finished when the handler is.
let done, handled = 0;
answer = (e) => {
    assert(e.canIntercept && e.info === 'why' && e.destination.getState().page === 2 && !e.destination.sameDocument, 'what is asked');
    e.intercept({ handler: () => { handled++; return new Promise((resolve) => { done = resolve; }); } });
};
const going = navigation.navigate('?page=2', { state: { page: 2 }, info: 'why' });
assert(location.search === '?page=2' && handled === 1 && navigation.transition, 'there, the handler running');
assert(settled(going.committed).value === navigation.currentEntry && navigation.currentEntry.getState().page === 2, 'committed');
done();
assert(settled(going.finished).value === navigation.currentEntry && !navigation.transition, 'finished');

// Cancelled, failed and overtaken.
answer = (e) => e.preventDefault();
const before = location.href;
history.pushState(null, '', '?no');
assert(location.href === before && settled(navigation.navigate('?no').finished).error.name === 'AbortError', 'cancelled');
answer = (e) => e.intercept({ handler: () => Promise.reject(new RangeError('no')) });
assert(settled(navigation.navigate('?fails').finished).error.name === 'RangeError' && location.search === '?fails', 'a handler that fails');
let signal;
answer = (e) => { if (!signal) { signal = e.signal; e.intercept({ handler: () => new Promise(() => {}) }); } };
const slow = navigation.navigate('?slow');
history.replaceState('s', '', '?over');
assert(signal.aborted && settled(slow.finished).error.name === 'AbortError' && history.state === 's', 'overtaken');

// Back to an entry, by its key; one that is cut off is disposed of.
answer = null;
const gone = navigation.currentEntry;
let disposed = 0;
gone.addEventListener('dispose', () => disposed++);
assert(settled(navigation.traverseTo(start.key).finished).value === start && location.href === startUrl, 'traverseTo');
assert(settled(navigation.traverseTo('none').finished).error.name === 'InvalidStateError', 'no such key');
history.pushState(null, '', '?new');
assert(disposed === 1 && gone.index === -1 && navigation.entries().length === 2, 'the entries ahead are gone');
navigation.updateCurrentEntry({ state: [1] });
assert(navigation.currentEntry.getState()[0] === 1, 'updateCurrentEntry');

// A link says what it is.
document.body.innerHTML = '<a id=a href="#link">link</a>';
let source = null;
answer = (e) => { source = e.sourceElement; };
document.getElementById('a').click();
assert(source && source.id === 'a' && location.hash === '#link', 'from a link');
console.log('navigation ok');
