// What VS Code's debugger and DevTools do beyond plain breakpoints: conditions,
// log points, variables set by scope, scripts to step past, async stacks and
// searching a script.

const { launch, page, until, fixture } = require('./cdp_client.js');

const served = launch(fixture);
const c = page(served);
const taken = (method, pred = () => true) => {
    const event = c.event(method, pred);
    c.events.splice(c.events.indexOf(event), 1);
    return event.params;
};

c.call('Debugger.enable');
c.call('Page.reload');
c.event('Page.loadEventFired');
const script = taken('Debugger.scriptParsed', (p) => p.url === 'bro://app/page.js');
const lines = c.call('Debugger.getScriptSource', { scriptId: script.scriptId }).scriptSource.split('\n');
const lineOf = (text) => lines.findIndex((l) => l.includes(text));
const counting = lineOf('clicks++');
const click = () => c.start('Runtime.evaluate', { expression: 'document.getElementById("add").click(), document.getElementById("count").textContent' });
const clicked = (id) => c.answer(id, 'the click').result.result.value;
const breakAt = (lineNumber, condition) =>
    c.call('Debugger.setBreakpointByUrl', { url: 'bro://app/page.js', lineNumber, condition }).breakpointId;

// ── A condition, and a log point ───────────────────────────────────────────
{
    const breakpointId = breakAt(counting, 'clicks === 1');
    assert(clicked(click()) === '1', 'not yet');
    const run = click();
    const p = taken('Debugger.paused');
    assert(p.hitBreakpoints.join() === breakpointId, 'when it holds');

    // A variable of the scope that has it.
    const frame = p.callFrames[0];
    const scopeNumber = frame.scopeChain.findIndex((s) => s.type !== 'global' &&
        c.call('Runtime.getProperties', { objectId: s.object.objectId }).result.some((v) => v.name === 'clicks'));
    assert(scopeNumber >= 0, 'the scope of clicks: ' + frame.scopeChain.map((s) => s.type));
    c.call('Debugger.setVariableValue', { scopeNumber, variableName: 'clicks', newValue: { value: 9 }, callFrameId: frame.callFrameId });
    assert(c.ask('Debugger.restartFrame', { callFrameId: frame.callFrameId }).error, 'a frame is not run again');
    assert(frame.canBeRestarted === false, 'as it says');
    c.call('Debugger.resume');
    assert(clicked(run) === '10', 'what was set is what it counts from');
    c.call('Debugger.removeBreakpoint', { breakpointId });
}
{
    // As DevTools sets one.
    const breakpointId = breakAt(counting, '/** DEVTOOLS_LOGPOINT */ console.log("before", clicks)\n\n//# sourceURL=debugger://logpoint');
    c.events.length = 0;
    assert(clicked(click()) === '11', 'it does not stop');
    const said = taken('Runtime.consoleAPICalled', (p) => p.args[0].value === 'before');
    assert(said.args[1].value === 10, 'it says: ' + JSON.stringify(said.args));
    c.call('Debugger.removeBreakpoint', { breakpointId });
}

// ── A library to step past ─────────────────────────────────────────────────
{
    // page.js is the library; what is evaluated is the page's own.
    const breakpointId = breakAt(counting);
    c.call('Debugger.setBlackboxPatterns', { patterns: ['page\\.js$'] });
    const run = click();
    assert(taken('Debugger.paused').hitBreakpoints.join() === breakpointId, 'a breakpoint in it stops');
    c.call('Debugger.stepOver');
    // Out to whatever called it, if that can be stopped in, or to the end.
    const stopped = () => c.events.find((e) => e.method === 'Debugger.paused');
    until(() => stopped() || c.replies.has(run), 'the step to end');
    const next = stopped();
    if (next) c.call('Debugger.resume');
    assert(!next || next.params.callFrames[0].url !== 'bro://app/page.js', 'a step does not stay in it');
    c.answer(run, 'the click');
    c.events.length = 0;

    assert(c.ask('Debugger.setBlackboxPatterns', { patterns: ['('] }).error, 'a pattern that is none');
    c.call('Debugger.setBlackboxPatterns', { patterns: [] });
    assert(c.ask('Debugger.setBlackboxedRanges', { scriptId: script.scriptId,
        positions: [{ lineNumber: 3, columnNumber: 0 }, { lineNumber: 1, columnNumber: 0 }] }).error, 'in order');

    // The next line only.
    c.call('Debugger.setBlackboxedRanges', { scriptId: script.scriptId,
        positions: [{ lineNumber: counting + 1, columnNumber: 0 }, { lineNumber: counting + 2, columnNumber: 0 }] });
    const again = click();
    taken('Debugger.paused');
    c.call('Debugger.stepInto');
    const at = taken('Debugger.paused').callFrames[0].location.lineNumber;
    assert(at === counting + 2, 'past the line: ' + at);
    c.call('Debugger.setBlackboxedRanges', { scriptId: script.scriptId, positions: [] });
    c.call('Debugger.resume');
    c.answer(again, 'the click');
    c.call('Debugger.removeBreakpoint', { breakpointId });
}

// ── Who waits for what is paused ───────────────────────────────────────────
{
    const source = 'async function inner() { await 0; debugger; } globalThis.outer = async function outer() { await inner(); }; outer(), 0';
    c.events.length = 0;
    // It may stop before the answer is sent, which then comes after the resume.
    const first = c.start('Runtime.evaluate', { expression: source });
    const p = taken('Debugger.paused');
    const waiting = p.asyncStackTrace && p.asyncStackTrace.callFrames.map((f) => f.functionName);
    c.call('Debugger.setAsyncCallStackDepth', { maxDepth: 0 });
    c.call('Debugger.resume');
    const ran = c.answer(first, 'what stopped');
    assert(ran.result && !ran.result.exceptionDetails, 'it ran on: ' + JSON.stringify(ran));
    assert(waiting && waiting.includes('outer'), 'the function that awaits it: ' + waiting);
    c.events.length = 0;
    const second = c.start('Runtime.evaluate', { expression: 'outer(), 0' });
    const plain = taken('Debugger.paused');
    c.call('Debugger.resume');
    c.answer(second, 'the second');
    assert(!plain.asyncStackTrace, 'none when none are wanted');
}

// ── Searching ──────────────────────────────────────────────────────────────
{
    const search = (query, more) => c.call('Debugger.searchInContent', { scriptId: script.scriptId, query, ...more }).result;
    const plain = search('CLICKS++');
    assert(plain.length === 1 && plain[0].lineNumber === counting && plain[0].lineContent.includes('clicks++'), 'as text');
    assert(search('CLICKS++', { caseSensitive: true }).length === 0, 'in its case');
    assert(search('^const|^let', { isRegex: true }).length >= 1, 'as an expression');
}

c.ws.close();
served.stop();
console.log('PASS test_cdp_debugger_steps');
