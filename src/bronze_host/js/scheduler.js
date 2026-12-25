// scheduler.postTask and scheduler.yield, TaskController and TaskSignal, and
// navigator.scheduling. The queues are here; host_scheduler.cpp gives each its
// turn in the frame. See docs/scheduler-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_scheduler;
    if (!native) return;

    const { AbortController, AbortSignal } = g;
    const construction = {};
    const priorities = ['user-blocking', 'user-visible', 'background'];
    const VISIBLE = 1;

    // Six queues, highest first: at each priority what yielded comes before
    // what was posted. A task moves when its signal's priority changes.
    const queues = [[], [], [], [], [], []];

    function report() {
        for (let i = 0; i < queues.length; i++) {
            if (queues[i].length) {
                native.top(i >> 1);
                return;
            }
        }
        native.top(3);
    }

    function levelOf(name, what) {
        const level = priorities.indexOf(String(name));
        if (level < 0) throw new TypeError(what + ": '" + name + "' is not a priority");
        return level;
    }

    // ---- signals ----------------------------------------------------------

    const levels = new WeakMap();  // TaskSignal -> {level, tasks: Set, followers: [], changing}

    class TaskPriorityChangeEvent extends g.Event {
        #previous;
        constructor(type, init) {
            super(type, init);
            if (!init || init.previousPriority === undefined) {
                throw new TypeError('TaskPriorityChangeEvent: previousPriority is needed');
            }
            this.#previous = priorities[levelOf(init.previousPriority, 'TaskPriorityChangeEvent')];
        }
        get previousPriority() { return this.#previous; }
        get [Symbol.toStringTag]() { return 'TaskPriorityChangeEvent'; }
    }

    class TaskSignal extends AbortSignal {
        get priority() { return priorities[levels.get(this).level]; }
        get [Symbol.toStringTag]() { return 'TaskSignal'; }
        static any(signals, init) {
            const signal = asTaskSignal(AbortSignal.any(signals), VISIBLE);
            const priority = init && init.priority;
            if (priority instanceof TaskSignal) {
                const from = levels.get(priority);
                levels.get(signal).level = from.level;
                from.followers.push(signal);
            } else if (priority !== undefined) {
                levels.get(signal).level = levelOf(priority, 'TaskSignal.any');
            }
            return signal;
        }
    }

    function asTaskSignal(signal, level) {
        Object.setPrototypeOf(signal, TaskSignal.prototype);
        signal.onprioritychange = null;
        levels.set(signal, { level, tasks: new Set(), followers: [], changing: false });
        return signal;
    }

    function setLevel(signal, level) {
        const s = levels.get(signal);
        if (s.changing) throw new g.DOMException('setPriority: the priority is changing already', 'NotAllowedError');
        if (s.level === level) return;
        s.changing = true;
        const previousPriority = priorities[s.level];
        s.level = level;
        for (const task of s.tasks) {
            const from = queues[task.queue];
            const at = from.indexOf(task);
            task.queue = level * 2 + (task.queue & 1);
            if (at < 0) continue;  // its delay is not over
            from.splice(at, 1);
            insert(task);
        }
        try {
            for (const follower of s.followers) setLevel(follower, level);
            const event = new TaskPriorityChangeEvent('prioritychange', { previousPriority });
            if (typeof signal.onprioritychange === 'function') signal.onprioritychange(event);
            signal.dispatchEvent(event);
        } finally {
            s.changing = false;
            report();
        }
    }

    class TaskController extends AbortController {
        constructor(init) {
            super();
            const priority = init && init.priority !== undefined ? init.priority : 'user-visible';
            asTaskSignal(this.signal, levelOf(priority, 'TaskController'));
        }
        setPriority(priority) { setLevel(this.signal, levelOf(priority, 'setPriority')); }
        get [Symbol.toStringTag]() { return 'TaskController'; }
    }

    // ---- tasks ------------------------------------------------------------

    let order = 0;
    // What the running task was posted with: a yield in it goes on the same way.
    let current = null;

    function insert(task) {
        const queue = queues[task.queue];
        let at = queue.length;
        while (at > 0 && queue[at - 1].order > task.order) at--;
        queue.splice(at, 0, task);
    }

    function enqueue(task) {
        task.order = ++order;
        insert(task);
        report();
    }

    function forget(task) {
        if (task.timer) g.clearTimeout(task.timer);
        const queue = queues[task.queue];
        const at = queue.indexOf(task);
        if (at >= 0) queue.splice(at, 1);
        settle(task);
    }

    function settle(task) {
        if (task.prioritySignal) levels.get(task.prioritySignal).tasks.delete(task);
        if (task.signal) task.signal.removeEventListener('abort', task.onabort);
    }

    function start(callback, signal, prioritySignal, level, continuation, delay) {
        return new Promise((resolve, reject) => {
            const task = {
                callback, signal, prioritySignal, resolve, reject, order: 0, timer: 0, onabort: null,
                queue: level * 2 + (continuation ? 0 : 1),
            };
            if (signal) {
                task.onabort = () => {
                    forget(task);
                    report();
                    reject(signal.reason);
                };
                signal.addEventListener('abort', task.onabort, { once: true });
            }
            if (prioritySignal) levels.get(prioritySignal).tasks.add(task);
            if (delay > 0) {
                task.timer = g.setTimeout(() => {
                    task.timer = 0;
                    enqueue(task);
                }, delay);
            } else {
                enqueue(task);
            }
        });
    }

    function runNext() {
        const queue = queues.find((q) => q.length);
        if (queue) {
            const task = queue.shift();
            settle(task);
            // Until 'done': the task's own microtasks still belong to it.
            current = { signal: task.signal, prioritySignal: task.prioritySignal, level: task.queue >> 1 };
            try {
                task.resolve(task.callback ? task.callback() : undefined);
            } catch (e) {
                task.reject(e);
            }
        }
        report();
    }

    native.on((what) => {
        if (what === 'run') {
            runNext();
        } else if (what === 'done') {
            current = null;
        } else if (what === 'reset') {
            for (const queue of queues) queue.length = 0;
            current = null;
            report();
        }
    });

    class Scheduler {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
        }
        postTask(callback, options) {
            try {
                if (typeof callback !== 'function') throw new TypeError('postTask: the callback is not a function');
                const { signal, priority, delay } = options || {};
                if (signal !== undefined && !(signal instanceof AbortSignal)) {
                    throw new TypeError('postTask: the signal is not an AbortSignal');
                }
                let prioritySignal = null;
                let level = VISIBLE;
                if (priority !== undefined) level = levelOf(priority, 'postTask');
                else if (signal instanceof TaskSignal) {
                    prioritySignal = signal;
                    level = levels.get(signal).level;
                }
                const wait = delay === undefined ? 0 : Number(delay);
                if (!(wait >= 0)) throw new TypeError('postTask: delay is not a time');
                if (signal && signal.aborted) return Promise.reject(signal.reason);
                return start(callback, signal || null, prioritySignal, level, false, wait);
            } catch (e) {
                return Promise.reject(e);
            }
        }
        yield() {
            const from = current;
            if (!from) return start(null, null, null, VISIBLE, true, 0);
            if (from.signal && from.signal.aborted) return Promise.reject(from.signal.reason);
            const level = from.prioritySignal ? levels.get(from.prioritySignal).level : from.level;
            // The continuation is the same task, its signals and all.
            return start(null, from.signal, from.prioritySignal, level, true, 0);
        }
        get [Symbol.toStringTag]() { return 'Scheduler'; }
    }

    class Scheduling {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
        }
        isInputPending(options) { return native.inputPending(Boolean(options && options.includeContinuous)); }
        get [Symbol.toStringTag]() { return 'Scheduling'; }
    }

    g.scheduler = new Scheduler(construction);
    g.Scheduler = Scheduler;
    g.TaskController = TaskController;
    g.TaskSignal = TaskSignal;
    g.TaskPriorityChangeEvent = TaskPriorityChangeEvent;
    if (g.document) {
        g.Scheduling = Scheduling;
        Object.defineProperty(g.navigator, 'scheduling', {
            value: new Scheduling(construction), enumerable: true, configurable: true,
        });
    }
})();
