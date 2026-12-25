// scheduler.postTask, yield, TaskController (host_scheduler.cpp).
const order = [];
const say = (s) => () => { order.push(s); return s; };
const all = [];
all.push(scheduler.postTask(say('low'), { priority: 'background' }));
all.push(scheduler.postTask(say('mid')));
all.push(scheduler.postTask(say('high'), { priority: 'user-blocking' }));
assert(order.length === 0, 'not at once');
let values = null;
Promise.all(all).then((v) => { values = v; });
assert(waitUntil(() => values), 'they run');
assert(order.join() === 'high,mid,low' && values.join() === 'low,mid,high', order.join() + ' ' + values);

// A priority changed while the task waits.
order.length = 0;
const c = new TaskController({ priority: 'background' });
let change = null;
c.signal.addEventListener('prioritychange', (e) => { change = e.previousPriority + '>' + c.signal.priority; });
scheduler.postTask(say('raised'), { signal: c.signal });
scheduler.postTask(say('mid'));
c.setPriority('user-blocking');
assert(change === 'background>user-blocking', change);
assert(waitUntil(() => order.length === 2) && order.join() === 'raised,mid', order.join());

// Aborted, and one that throws.
const gone = new TaskController(); let why = [];
scheduler.postTask(say('never'), { signal: gone.signal }).catch((e) => why.push(e.name));
gone.abort();
scheduler.postTask(() => { throw new RangeError('x'); }).catch((e) => why.push(e.name));
assert(waitUntil(() => why.length === 2) && why.join() === 'AbortError,RangeError' && !order.includes('never'), why.join());

// A continuation goes before the tasks of its priority.
order.length = 0;
scheduler.postTask(async () => { order.push('a1'); await scheduler.yield(); order.push('a2'); });
scheduler.postTask(say('b'));
assert(waitUntil(() => order.length === 3) && order.join() === 'a1,a2,b', order.join());

// A delay is of the page's clock.
const t0 = performance.now(); let at = 0;
scheduler.postTask(() => { at = performance.now(); }, { delay: 50 });
assert(waitUntil(() => at) && at - t0 >= 50, 'after ' + (at - t0));
assert(navigator.scheduling.isInputPending() === false, 'no input here');
assert(TaskSignal.any([c.signal], { priority: c.signal }).priority === 'user-blocking', 'TaskSignal.any');
console.log('scheduler ok');
