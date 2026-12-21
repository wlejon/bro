// Test: Closed-loop agent control commands (`prove-layout`, `repair-layout`,
// `snapshot`, `timeline-track`, `branch`, `restore`, `diff`, `check-app`)
// driven through the exact same ControlServer command pipeline as `bro-ctl`.

function run() {
    var id = controlCommand.apply(null, arguments);
    for (var i = 0; i < 400; i++) {
        var r = controlResult(id);
        if (r) return r;
        advanceTime(16);
    }
    throw new Error('no reply to ' + Array.prototype.join.call(arguments, ' '));
}

function okJson() {
    var r = run.apply(null, arguments);
    assert(r.ok, Array.prototype.join.call(arguments, ' ') + ' failed: ' + r.payload);
    return JSON.parse(r.payload);
}

// 1. Setup an overflowing flex panel + live Box3D world
var panel = document.createElement('div');
panel.id = 'ctl-loop-panel';
panel.style.cssText = 'display:flex; width:400px; padding:20px; column-gap:24px; box-sizing:border-box; background:#141820; color:#f4f7fb;';
for (var i = 0; i < 3; i++) {
    var cell = document.createElement('div');
    cell.id = 'ctl-cell-' + i;
    cell.textContent = 'Item ' + i;
    cell.style.cssText = 'flex-basis:160px; flex-shrink:0; min-width:150px; height:40px; box-sizing:border-box;';
    panel.appendChild(cell);
}
document.body.appendChild(panel);
flush();

globalThis.__ctlWorld = bro.dynamics.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
__ctlWorld.addBox({ mass: 0, position: [0, -0.5, 0], half: [10, 0.5, 10] });
globalThis.__ctlBox = __ctlWorld.addBox({ half: [0.3, 0.3, 0.3], position: [0, 2.0, 0], mass: 1.0 });

// 2. Attach live Box3D world to bro-ctl's managed timeline and take initial snapshot
var trk = okJson('timeline-track', 'dynamics', '__ctlWorld', '--name=phys', '--bodies=[__ctlBox]');
assert(trk.tracked === 'phys' && trk.tracks.indexOf('dom') >= 0 && trk.tracks.indexOf('phys') >= 0,
    'expected dom + phys tracks: ' + JSON.stringify(trk));

var s0 = okJson('snapshot', 'initial');
assert(typeof s0.hash === 'string' && s0.hash.length === 64, 'expected 64-char BLAKE3 commit hash');

// 3. prove-layout & check-app should fail BEFORE repair
var preProof = okJson('prove-layout', '#ctl-loop-panel', '--min-width=340', '--max-width=1200', '--min-item-width=90', '--no-media');
assert(preProof.proven === false && preProof.status === 'COUNTEREXAMPLE',
    'expected COUNTEREXAMPLE before repair: ' + JSON.stringify(preProof));

var preGate = okJson('check-app', '#ctl-loop-panel', '--min-width=340', '--max-width=1200', '--min-item-width=90', '--no-media');
assert(preGate.ok === false && preGate.layout.proven === false, 'check-app must fail before repair');

// 4. Branch off for speculative CEGIS repair + physics step
var br = okJson('branch', 'cegis-fix', '--checkout');
assert(br.branch === 'cegis-fix' && br.checkedOut === true, 'branch --checkout failed: ' + JSON.stringify(br));

var rep = okJson('repair-layout', '#ctl-loop-panel', '--cegis', '--min-width=340', '--max-width=1200', '--min-item-width=90', '--no-media');
assert(rep.ok === true && rep.proven === true && rep.status === 'PROVEN' && rep.mode === 'cegis',
    'bro-ctl repair-layout --cegis failed: ' + JSON.stringify(rep));
assert(rep.edits.length > 0, 'expected inline CSS edits from CEGIS repair');

// Step physics on this branch
for (var f = 0; f < 30; f++) __ctlWorld.step(1 / 60, 2);
var fallenY = __ctlWorld.pose(__ctlBox)[1];
assert(fallenY < 1.5, 'box should have fallen during speculative branch, got y=' + fallenY);

var s1 = okJson('snapshot', 'repaired-and-stepped');
var postGate = okJson('check-app', '#ctl-loop-panel', '--min-width=340', '--max-width=1200', '--min-item-width=90', '--no-media');
assert(postGate.layout.proven === true && postGate.layout.status === 'PROVEN',
    'check-app layout proof must pass after CEGIS repair: ' + JSON.stringify(postGate.layout));

// 5. diff between s0 and s1 must show both dom and phys changed
var d = okJson('diff', s0.hash, s1.hash);
assert(d.identical === false && d.tracks && d.tracks.dom && d.tracks.dom.changed === true &&
       d.tracks.phys && d.tracks.phys.changed === true,
    'diff must detect changed dom and phys tracks: ' + JSON.stringify(d));

// 6. restore s0 must roll back BOTH the DOM edits AND the Box3D falling box!
var rst = okJson('restore', s0.hash);
assert(rst.restoredTracks >= 2, 'restore should restore >= 2 tracks: ' + JSON.stringify(rst));
var restoredY = __ctlWorld.pose(__ctlBox)[1];
assert(Math.abs(restoredY - 2.0) < 1e-5, 'Box3D box pose not restored: y=' + restoredY);
var afterRestoreProof = okJson('prove-layout', '#ctl-loop-panel', '--min-width=340', '--max-width=1200', '--min-item-width=90', '--no-media');
assert(afterRestoreProof.proven === false, 'DOM edits were not rolled back by restore');

// 7. restore cegis-fix branch brings the repaired layout back cleanly
okJson('restore', 'cegis-fix');
var finalProof = okJson('prove-layout', '#ctl-loop-panel', '--min-width=340', '--max-width=1200', '--min-item-width=90', '--no-media');
assert(finalProof.proven === true && finalProof.status === 'PROVEN', 'restoring cegis-fix branch failed');

// 8. Adversarial audit regression [M1]: non-finite numeric options must fail cleanly,
//    and check-app --min-apca must not collide with proveLayout's minApca.
var badNum = run('prove-layout', '#ctl-loop-panel', '--max-width=NaN');
assert(!badNum.ok && badNum.payload.indexOf('non-finite') >= 0,
    'expected clean non-finite option error, got: ' + JSON.stringify(badNum));
var gateApca = okJson('check-app', '#ctl-loop-panel', '--min-width=340', '--max-width=1200', '--min-item-width=90', '--no-media', '--min-apca=60');
assert(gateApca.layout.proven === true, 'check-app --min-apca=60 must not break proveLayout');

// 9. Verify help lists all new commands
var help = run('help');
assert(help.ok && help.payload.indexOf('prove-layout') >= 0 && help.payload.indexOf('repair-layout') >= 0 &&
       help.payload.indexOf('snapshot') >= 0 && help.payload.indexOf('check-app') >= 0,
       'help missing new closed-loop commands');

panel.remove();
console.log('PASS test_agent_control_loop: prove-layout + repair-layout --cegis + snapshot/branch/restore/diff (DOM+Box3D) + check-app');
