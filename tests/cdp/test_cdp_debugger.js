// Debugging a page over the protocol: scripts, breakpoints, scopes, stepping
// and exceptions; and the dialogs and file picker a client answers.

const { launch, page, until, fixture } = require('./cdp_client.js');

const served = launch(fixture);
const c = page(served);
const taken = (method, pred = () => true) => {
    const event = c.event(method, pred);
    c.events.splice(c.events.indexOf(event), 1);
    return event.params;
};
const lineOf = (source, text) => {
    const at = source.split('\n').findIndex((l) => l.includes(text));
    assert(at >= 0, 'the source has ' + text);
    return at;
};

// ── Breakpoints ────────────────────────────────────────────────────────────
c.call('Debugger.enable');
c.call('Page.reload');       // what is compiled from here on can be stopped
c.event('Page.loadEventFired');
const script = taken('Debugger.scriptParsed', (p) => p.url === 'bro://app/page.js');
const source = c.call('Debugger.getScriptSource', { scriptId: script.scriptId }).scriptSource;
const counting = lineOf(source, 'clicks++');
const set = c.call('Debugger.setBreakpointByUrl', { url: 'bro://app/page.js', lineNumber: counting });
assert(set.locations.length === 1 && set.locations[0].lineNumber === counting, 'its place: ' + JSON.stringify(set));
assert(c.ask('Debugger.setBreakpointByUrl', { url: 'bro://app/page.js', lineNumber: counting }).error, 'not twice');
assert(c.call('Debugger.getPossibleBreakpoints', { start: { scriptId: script.scriptId, lineNumber: 0 } })
           .locations.some((l) => l.lineNumber === counting), 'and among those possible');

const click = () => c.start('Runtime.evaluate', { expression: 'document.getElementById("add").click(), document.getElementById("count").textContent' });
let run = click();
{
    const p = taken('Debugger.paused');
    assert(p.hitBreakpoints.join() === set.breakpointId, 'the breakpoint hit: ' + p.hitBreakpoints);
    const frame = p.callFrames[0];
    assert(frame.url === 'bro://app/page.js' && frame.location.lineNumber === counting, 'where: ' + JSON.stringify(frame.location));

    const local = frame.scopeChain.find((s) => s.type === 'local');
    const variables = c.call('Runtime.getProperties', { objectId: local.object.objectId }).result;
    assert(variables.some((v) => v.name === 'e' && v.value.type === 'object'), 'the event in scope: ' + variables.map((v) => v.name));
    const at = (expression) => c.call('Debugger.evaluateOnCallFrame', { callFrameId: frame.callFrameId, expression, returnByValue: true });
    assert(at('clicks + 1').result.value === 1, 'evaluated in the frame');
    assert(at('nowhere').exceptionDetails, 'and what throws');
    assert(at('clicks = 40').result.value === 40, 'a variable changed');
    assert(c.value('1 + 1') === 2, 'the page still answers');

    c.call('Debugger.stepOver');
    taken('Debugger.resumed');
    const next = taken('Debugger.paused').callFrames[0];
    assert(next.location.lineNumber === counting + 1, 'one line on: ' + next.location.lineNumber);
    assert(c.ask('Debugger.evaluateOnCallFrame', { callFrameId: frame.callFrameId, expression: '1' }).error, 'the old frame is gone');
    c.call('Debugger.resume');
    taken('Debugger.resumed');
}
assert(c.answer(run, 'the click').result.result.value === '41', 'the page went on with what was changed');
assert(c.ask('Debugger.resume').error, 'nothing to resume');

c.call('Debugger.removeBreakpoint', { breakpointId: set.breakpointId });
assert(c.answer(click(), 'a click without it').result.result.value === '42', 'it is gone');

// ── One set before its script is there ─────────────────────────────────────
c.call('Debugger.setBreakpointByUrl', { urlRegex: 'page\\.js$', lineNumber: lineOf(source, 'console.log') });
c.events.length = 0;
c.call('Page.reload');
{
    const p = taken('Debugger.paused');
    assert(p.callFrames[0].url === 'bro://app/page.js', 'paused as the page loads');
    c.call('Debugger.setBreakpointsActive', { active: false });
    c.call('Debugger.resume');
    c.event('Page.loadEventFired');
}

// ── Exceptions ─────────────────────────────────────────────────────────────
c.call('Debugger.setPauseOnExceptions', { state: 'all' });
run = c.start('Runtime.evaluate', { expression: 'try { null.x; } catch (e) { "caught"; }' });
{
    const p = taken('Debugger.paused');
    assert(p.reason === 'exception' && p.data.className === 'TypeError', 'why: ' + p.reason + ' ' + JSON.stringify(p.data));
    c.call('Debugger.setPauseOnExceptions', { state: 'none' });
    c.call('Debugger.resume');
    c.answer(run, 'what threw');
}

// ── Dialogs and the file picker ────────────────────────────────────────────
run = c.start('Runtime.evaluate', { expression: 'prompt("Your name?", "nobody")' });
{
    const p = taken('Page.javascriptDialogOpening');
    assert(p.type === 'prompt' && p.message === 'Your name?' && p.defaultPrompt === 'nobody', 'a prompt: ' + JSON.stringify(p));
    c.call('Page.handleJavaScriptDialog', { accept: true, promptText: 'Ada' });
    assert(c.answer(run, 'the prompt').result.result.value === 'Ada', 'answered');
    assert(c.ask('Page.handleJavaScriptDialog', { accept: true }).error, 'and closed');
}
run = c.start('Runtime.evaluate', { expression: 'confirm("Sure?")' });
taken('Page.javascriptDialogOpening');
c.call('Page.handleJavaScriptDialog', { accept: false });
assert(c.answer(run, 'the question').result.result.value === false, 'declined');

c.call('Page.setInterceptFileChooserDialog', { enabled: true });
c.value('document.getElementById("file").click(), 0');
const chooser = taken('Page.fileChooserOpened');
assert(chooser.mode === 'selectSingle', 'one file');
c.call('DOM.setFileInputFiles', { backendNodeId: chooser.backendNodeId, files: [fixture + '/style.css'] });
assert(c.value('document.getElementById("file").files[0].name') === 'style.css', 'the file it was given');

// ── Coverage ───────────────────────────────────────────────────────────────
assert(c.ask('Profiler.takePreciseCoverage').error, 'nothing is counted yet');
c.call('Profiler.enable');
c.call('Profiler.startPreciseCoverage', { callCount: true, detailed: true });
c.events.length = 0;
c.call('Page.reload');
c.event('Page.loadEventFired');
{
    // What ran since the last taking, of all the page's functions.
    const ran = () => c.call('Profiler.takePreciseCoverage').result.flatMap((s) => s.functions)
        .filter((f) => f.ranges[0].count > 0);
    const loading = ran();
    assert(loading.length > 0 && loading.every((f) => f.ranges[0].endOffset > f.ranges[0].startOffset), 'what loading ran');
    assert(ran().length === 0, 'nothing since');
    c.value('document.getElementById("add").click(), 0');
    assert(ran().length > 0, 'the handler of a click');
    c.call('Profiler.stopPreciseCoverage');
    assert(c.ask('Profiler.takePreciseCoverage').error, 'and it is over');
}

// A client that leaves a page paused lets it go.
c.start('Runtime.evaluate', { expression: 'debugger; 1' });
taken('Debugger.paused');
c.ws.close();
const again = page(served);
assert(again.value('2 + 2') === 4, 'the page runs on');

again.ws.close();
served.stop();
console.log('PASS test_cdp_debugger');
