// A Notification is an EventTarget: its handlers and listeners, `once`,
// `signal` and handleEvent objects.
notifications({ clear: true });
const n = new Notification('Ready', { tag: 'events' });
assert(n instanceof EventTarget && String(n) === '[object Notification]', 'an EventTarget');
assert(n.onclick === null && n.onshow === null, 'handlers start null');
n.onclick = 'no function';
assert(n.onclick === null, 'and take functions only');

const heard = [];
const once = () => heard.push('once');
n.onclick = () => heard.push('handler');
n.addEventListener('click', once, { once: true });
n.addEventListener('click', { handleEvent(e) { heard.push(this === e.target ? 'wrong' : 'object'); } });
const stop = new AbortController();
n.addEventListener('click', () => heard.push('signal'), { signal: stop.signal });
advanceTime(16);
const id = notifications()[0].id;
const click = () => {
    heard.length = 0;
    clickNotification(id);
    advanceTime(16);
    return heard.join();
};
assert(click() === 'handler,once,object,signal', 'in order: ' + heard.join());
stop.abort();
assert(click() === 'handler,object', 'once and signal are over: ' + heard.join());

// The page's own dispatch.
heard.length = 0;
assert(n.dispatchEvent(new Event('click')) === true && heard.join() === 'handler,object', 'dispatchEvent');

// With its last listener gone, a click is the window's.
const other = new Notification('Quiet', { tag: 'events-2' });
advanceTime(16);
let atWindow = 0;
const onWindow = () => atWindow++;
window.addEventListener('notificationclick', onWindow);
const f = () => heard.push('f');
other.addEventListener('click', f);
other.removeEventListener('click', f);
clickNotification(notifications().find((r) => r.title === 'Quiet').id);
advanceTime(16);
assert(atWindow === 1, 'notificationclick at the window: ' + atWindow);
window.removeEventListener('notificationclick', onWindow);

n.close();
other.close();
advanceTime(16);
notifications({ clear: true });
console.log('notification events ok');
