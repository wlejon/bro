// BroadcastChannel between the page, a frame and a worker
// (docs/broadcast-channel-api.js).
const until = (pred, ms = 15000) => {
    const end = Date.now() + ms;
    while (!pred() && Date.now() < end) { advanceTime(16); wallSleep(2); }
    return pred();
};
const nameOf = (fn) => { try { fn(); return ''; } catch (e) { return e.name; } };

const listen = (channel) => {
    const heard = [];
    channel.onmessage = (e) => heard.push(e);
    return heard;
};

const one = new BroadcastChannel('news');
const two = new BroadcastChannel('news');
const other = new BroadcastChannel('other');
const oneHeard = listen(one), twoHeard = listen(two), otherHeard = listen(other);
assert(one.name === 'news' && one instanceof EventTarget, 'a channel');

const sent = new Map([['a', new Uint8Array([1, 2])]]);
one.postMessage(sent);
assert(twoHeard.length === 0, 'the event is a task of its own');
assert(until(() => twoHeard.length === 1), 'the other of the name hears');
const event = twoHeard[0];
assert(event instanceof MessageEvent && event.data !== sent && event.data.get('a')[1] === 2, 'a clone');
assert(event.origin === location.origin, 'origin: ' + event.origin);
assert(oneHeard.length === 0 && otherHeard.length === 0, 'not itself, nor another name');

// ---- a worker, and a frame
const worker = new Worker(URL.createObjectURL(new Blob([`
    const channel = new BroadcastChannel('news');
    channel.onmessage = (e) => { if (e.data.ask) channel.postMessage({ worker: e.data.ask + 1 }); };
    postMessage('ready');
`], { type: 'text/javascript' })));
let ready = false;
worker.onmessage = () => { ready = true; };
assert(until(() => ready), 'the worker starts');
one.postMessage({ ask: 1 });
assert(until(() => oneHeard.length === 1) && oneHeard[0].data.worker === 2, 'the worker answers all');
assert(until(() => twoHeard.length === 3), 'and the other hears both');
worker.terminate();

const frame = document.createElement('iframe');
frame.setAttribute('src', 'iframe_child');
document.body.appendChild(frame);
assert(until(() => frame.contentWindow && frame.contentWindow.BroadcastChannel), 'the frame loads');
const inside = new frame.contentWindow.BroadcastChannel('news');
const insideHeard = [];
inside.addEventListener('message', (e) => insideHeard.push(e.data));
two.postMessage('to the frame');
assert(until(() => insideHeard.length === 1) && insideHeard[0] === 'to the frame', 'the frame hears');

// ---- closing, and what cannot be sent
two.close();
one.postMessage('last');
assert(until(() => insideHeard.length === 2), 'still sent');
flush();
assert(twoHeard.length === 3, 'a closed channel hears nothing: ' + twoHeard.length);
assert(nameOf(() => two.postMessage(1)) === 'InvalidStateError', 'nor sends');
assert(nameOf(() => one.postMessage(() => {})) === 'DataCloneError', 'a function');
assert(nameOf(() => new BroadcastChannel()) === 'TypeError', 'no name');
one.close();
other.close();
frame.remove();
console.log('broadcast channel ok');
