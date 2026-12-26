// bro.eye.why: each way a thing is not seen, made, and named.

const kinds = (w) => w.reasons.map((r) => r.kind).join(' ');
function says(what, w, kind, about) {
    assert(!w.seen && w.reasons.length && w.reasons[0].kind === kind, `${what}: expected ${kind}, got seen ${w.seen}, "${kinds(w)}" ${JSON.stringify(w)}`);
    if (about !== undefined) assert(w.reasons[0].node === about, `${what}: about '${w.reasons[0].node}', not '${about}'`);
}

// ---- elements ---------------------------------------------------------------
document.body.innerHTML = `
<style>
  body { margin: 0; background: #fff; } div { width: 100px; height: 40px; }
  #none { display: none } #vis { visibility: hidden } #clear { opacity: 0 }
  #far { position: absolute; left: 5000px; top: 0; background: red }
  #box { overflow: hidden } #tall { height: 300px } #out { background: red }
  #under, #lid { position: absolute; left: 200px; top: 100px } #under { background: red } #lid { background: blue }
  #same { background: #fefefe } #plain { background: #080 } #bare { }
</style>
<div id=plain></div><div id=none><div id=kid></div></div><div id=vis></div><div id=clear></div><div id=far></div>
<div id=box><div id=tall></div><div id=out></div></div><div id=under></div><div id=lid></div><div id=same></div><div id=bare></div>
<span id=empty></span><details id=shut><summary>More</summary><p><b id=in>Words</b></p></details>`;
flush();
const why = (id) => bro.eye.why(document.getElementById(id));
const plain = why('plain');
assert(plain.seen && plain.pixels > 3000 && plain.contrast > 30 && !plain.reasons.length, JSON.stringify(plain));
assert(plain.box.map(Math.round).join() === '0,0,100,40', 'its pixels are its box: ' + plain.box);
says('display none', why('none'), 'hidden', '');
says('in display none', why('kid'), 'hidden', 'div#none');
says('in a closed details', why('in'), 'hidden', 'details#shut');
says('visibility', why('vis'), 'hidden', '');
says('opacity', why('clear'), 'transparent', '');
says('past the right', why('far'), 'off-screen');
says('past its box', why('out'), 'clipped', 'div#box');
says('under another', why('under'), 'covered', 'div#lid');
assert(['blends-in', 'draws-nothing'].includes(why('same').reasons[0].kind), JSON.stringify(why('same')));
says('nothing in it', why('bare'), 'draws-nothing');
says('no box', why('empty'), 'no-size');
says('not in the page', bro.eye.why(document.createElement('div')), 'detached');
assert(document.getElementById('under').getAttribute('style') === null, 'the element is left as it was');

// ---- nodes ------------------------------------------------------------------
document.body.innerHTML = '<canvas width=320 height=240></canvas>';
flush();
const scene = document.querySelector('canvas').getContext('scene');
if (!scene) missingGpuContext('scene');
else {
    scene.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 0, 10], target: [0, 0, 0] });
    scene.setAmbient({ color: [0.6, 0.6, 0.6] });
    const sun = scene.createLight('sun', { type: 'directional' });
    sun.lookAt([-1, -2, -3]);
    const box = (name, at, size = 1, color = [0.9, 0.1, 0.1, 1]) => {
        const n = scene.createMesh({ name, mesh: Mesh.box(size, size, size), color });
        n.position = at;
        return n;
    };
    const at = (n) => bro.eye.why(scene, n);
    const good = box('good', [2, 0, 0]);
    const g = at('good');
    assert(g.seen && g.pixels > 100 && !g.reasons.length, JSON.stringify(g));
    assert(good.visible === true, 'the node is left as it was');

    says('hidden', (good.visible = false, at(good)), 'hidden', '');
    good.visible = true;
    const group = scene.createNode('group');
    says('an empty group', at(group), 'nothing-to-draw');
    const child = box('child', [-2, 0, 0]);
    group.addChild(child);
    group.visible = false;
    says('its parent hidden', at(child), 'hidden', 'group');
    group.visible = true;
    assert(at(group).seen, 'a group counts with what is under it');

    says('behind', at(box('back', [0, 0, 30])), 'behind-camera');
    says('beside', at(box('side', [60, 0, 0])), 'off-screen');
    says('too far', at(box('distant', [0, 0, -500])), 'too-far');
    says('tiny', at(box('speck', [0, 2, 0], 0.001)), 'too-small');
    const flat = box('flat', [0, 2, 0]);
    flat.scale = [1, 0, 1];
    says('no height', at(flat), 'flat', '');
    const clear = box('clear', [0, 2, 0], 1, [1, 1, 1, 0]);
    says('clear', at(clear), 'transparent');

    box('wall', [0, -2, 3], 2);
    says('behind a wall', at(box('hiddenBox', [0, -2.4, 0], 0.5)), 'covered', 'wall');

    // A triangle wound the other way round.
    const turned = scene.createMesh({
        name: 'turned', color: [1, 1, 1, 1],
        mesh: new Mesh({ positions: Float32Array.of(-1, 2, 0, 0, 3, 0, 1, 2, 0), normals: Float32Array.of(0, 0, 1, 0, 0, 1, 0, 0, 1), indices: Uint32Array.of(0, 1, 2) }),
    });
    says('turned away', at(turned), 'faces-away');
    turned.setCullMode('none');
    assert(at(turned).seen, 'and seen from both sides');

    try { at('nobody'); assert(false, 'an unknown name throws'); } catch (e) { assert(/nobody/.test(e.message), e.message); }
}
console.log('PASS');
