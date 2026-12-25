// Every task, timer and animation frame callback has its microtask checkpoint
// before the next one runs, and a rejection is told of in its turn among the
// queued tasks.

function reached(log, n) { return waitUntil(() => log.length >= n); }

{
    const log = [];
    const both = (name) => () => { log.push(name); Promise.resolve().then(() => log.push(name + ' job')); };
    requestAnimationFrame(both('raf1'));
    requestAnimationFrame(both('raf2'));
    assert(reached(log, 4), 'both frames ran');
    assert(log.join() === 'raf1,raf1 job,raf2,raf2 job', log.join());

    log.length = 0;
    setTimeout(both('timer1'), 0);
    setTimeout(both('timer2'), 0);
    assert(reached(log, 4), 'both timers ran');
    assert(log.join() === 'timer1,timer1 job,timer2,timer2 job', log.join());
}

// A handler attached by a task queued before the notice is in time; one
// attached by the task after it is not.
{
    const log = [];
    const heard = (e) => { e.preventDefault(); log.push('unhandled ' + e.reason); };
    addEventListener('unhandledrejection', heard);
    let late;
    const onMessage = (e) => {
        if (e.data === 'attach') Promise.resolve().then(() => late.catch(() => log.push('caught')));
        else log.push(e.data);
    };
    addEventListener('message', onMessage);
    setTimeout(() => {
        late = Promise.reject('late');
        postMessage('attach', '*');
        setTimeout(() => postMessage('end', '*'), 40);
    }, 0);
    assert(waitUntil(() => log.includes('end')), 'the messages came');
    assert(log.join() === 'caught,end', log.join());

    log.length = 0;
    setTimeout(() => { Promise.reject('alone'); }, 0);
    assert(reached(log, 1), 'the rejection is told of');
    assert(log.join() === 'unhandled alone', log.join());
    removeEventListener('unhandledrejection', heard);
    removeEventListener('message', onMessage);
}
