// bro.profiler.hotspots and compare, and the `profile` control command: the
// report of where an app's time goes (docs/profiler-api.js, src/bronze_host/
// profile_*.cpp). Asserted is what a report must say of work whose place is
// known, not how long anything took.

const supported = (process.platform === 'win32' && process.arch === 'x64') ||
                  (process.platform === 'linux' && process.arch === 'x64') ||
                  (process.platform === 'darwin' && process.arch === 'arm64');

function spinForReport(n) {
    let acc = 0;
    for (let i = 0; i < n; i++) acc = (acc + (Math.sqrt(i * 3 + 1) | 0)) & 0xfffff;
    return acc;
}

function burnForReport(ms) {
    const until = Date.now() + ms;
    let sink = 0;
    while (Date.now() < until) sink += spinForReport(20000);
    return sink;
}

let threw = false;
try { bro.profiler.hotspots(42); } catch (e) { threw = e instanceof TypeError; }
assert(threw, 'hotspots() needs a function');
threw = false;
try { bro.profiler.compare({}, {}); } catch (e) { threw = e instanceof TypeError; }
assert(threw, 'compare() refuses what is no report');

if (supported) {
    // (A loaded machine takes fewer samples a second than are asked for, so it is given longer.)
    let light = null;
    for (const ms of [250, 1000, 4000]) {
        light = bro.profiler.hotspots(() => burnForReport(ms), { hz: 2000, label: 'light' });
        if (light.samples > 30) break;
    }
    assert(light.broProfile === 1 && light.label === 'light' && light.about === 'main', 'a report of the main thread');
    assert(light.samples > 30 && light.busyMs > 60, 'sampled: ' + light.samples + ', busy ' + light.busyMs);
    const spin = light.functions.find((f) => f.kind === 'js' && f.name.indexOf('spinForReport') >= 0);
    assert(spin && spin.totalMs > 0.4 * light.busyMs, 'the busy function leads:\n' + light.text);
    assert(/test_profiler_report\.js$/.test(spin.file) && spin.line > 0, 'named by file and line: ' + JSON.stringify(spin));
    assert(light.functions.every((f) => f.totalMs >= f.selfMs - 0.01), 'total holds own time');
    assert(light.lines.some((l) => l.ms > 0.2 * light.busyMs && /Math\.sqrt|spinForReport|for \(/.test(l.source)),
           'the hot line, with its text: ' + JSON.stringify(light.lines.slice(0, 4)));
    assert(light.paths.some((p) => p.frames.some((f) => f.indexOf('spinForReport') >= 0)), 'the hot path');
    assert(light.text.indexOf('spinForReport') >= 0, 'the text names it');

    // Frames, and the part of them the work was in.
    const step = () => { burnForReport(20); if (stepping) requestAnimationFrame(step); };
    let stepping = true;
    requestAnimationFrame(step);
    const framed = bro.profiler.hotspots(() => { for (let i = 0; i < 12; i++) advanceTime(16); }, { hz: 2000 });
    stepping = false;
    advanceTime(16);
    assert(framed.frames.count >= 10 && framed.frames.count <= 13, 'a frame a step: ' + JSON.stringify(framed.frames));
    assert(framed.phases[0].name === 'script', 'the work was in the script part: ' + JSON.stringify(framed.phases));

    // The same against itself says nothing; against more work, what grew.
    const same = bro.profiler.compare(light, light);
    assert(same.per === 'second' && same.slower.length === 0 && same.faster.length === 0, 'no change: ' + same.text);
    const idle = bro.profiler.hotspots(() => wallSleep(250), { hz: 2000 });
    const grew = bro.profiler.compare(idle, light);
    assert(grew.slower.some((r) => r.what === 'function' && r.name.indexOf('spinForReport') >= 0),
           'the new work is named: ' + grew.text);

    // A body that throws leaves nothing running.
    threw = false;
    try { bro.profiler.hotspots(() => { throw new Error('mine'); }); } catch (e) { threw = e.message === 'mine'; }
    assert(threw && bro.profiler.running === false, 'the error comes through, the profile is gone');

    // The control command, over real time.
    const id = controlCommand('profile', '0.3', '--json', '--hz=2000');
    let reply = null;
    const deadline = Date.now() + 30000;
    while (!reply && Date.now() < deadline) {
        burnForReport(10);
        advanceTime(16);
        reply = controlResult(id);
    }
    assert(reply && reply.ok, 'profile replied: ' + JSON.stringify(reply));
    const asked = JSON.parse(reply.payload);
    assert(asked.broProfile === 1 && asked.functions.some((f) => f.name.indexOf('spinForReport') >= 0),
           'and its report names the work');
    console.log(light.text);
}
