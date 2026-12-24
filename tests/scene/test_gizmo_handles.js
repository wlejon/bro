// bro.gizmo.configure's `handles` (which are shown and grabbed) and `snap` (drags by whole steps), through the
// real mouse; and what used to fail without a word: an unknown mode, a throwing handler, position as {x, y, z}.
const c = document.createElement('canvas');
c.width = 400; c.height = 300;
c.style.cssText = 'position:absolute;left:0;top:0;width:400px;height:300px';
document.body.appendChild(c);
flush();
const s = c.getContext('scene');
if (!s) {
    missingGpuContext('scene');
} else {
    s.setBounce(false);
    s.setRenderScale(0.25);
    s.setCamera({ fov: 60, near: 0.1, far: 1000, position: [7, 6, 9], target: [0, 0, 0] });
    const sel = { x: 0, y: 0, z: 0, turned: 0, moves: 0 };
    const handlers = {
        position: () => ({ x: sel.x, y: sel.y, z: sel.z }),
        translate: (x, y, z) => { sel.x += x; sel.y += y; sel.z += z; sel.moves++; },
        rotate: (x, y, z, w) => { sel.turned += 2 * Math.atan2(y, w); sel.moves++; },
    };
    bro.gizmo.attach(handlers);
    const survey = (mode) => {
        bro.gizmo.setMode(mode);
        flush();
        const at = {};
        for (let y = 50; y <= 250; y += 6) for (let x = 100; x <= 300; x += 6) {
            mouseMove(x, y);
            const h = bro.gizmo.hovered;
            if (h) (at[h] ??= []).push([x, y]);
        }
        return at;
    };
    const names = (at) => Object.keys(at).sort().join();

    assert(names(survey('translate')) === 'x,xy,xz,y,yz,z', 'every translate handle by default');
    bro.gizmo.configure({ handles: { translate: ['x', 'z', 'xz'], rotate: ['y'] } });
    const move = survey('translate'), turn = survey('rotate');
    assert(names(move) === 'x,xz,z', 'a floor\'s handles: ' + names(move));
    assert(names(turn) === 'y', 'one ring: ' + names(turn));
    const scale = survey('scale');
    assert(scale.x && scale.y && scale.z, 'a mode not named keeps its own: ' + names(scale));

    // Drags by steps; the pointer goes there in small moves, so most give nothing.
    const drag = ([x, y], dx, dy) => { mouseMove(x, y); mouseDown(x, y); for (let i = 1; i <= 20; i++) mouseMove(x + dx * i / 20, y + dy * i / 20); mouseUp(x + dx, y + dy); flush(); };
    const whole = (v, step) => Math.abs(v / step - Math.round(v / step)) < 1e-3;
    bro.gizmo.configure({ snap: { translate: 0.5, rotate: Math.PI / 12 } });
    bro.gizmo.setMode('translate');
    flush();
    drag(move.xz[0], 60, 10);
    assert(sel.moves === 20 && Math.hypot(sel.x, sel.z) > 0.4, `moved in the plane (${sel.x}, ${sel.z}, ${sel.moves} moves)`);
    assert(whole(sel.x, 0.5) && whole(sel.z, 0.5) && Math.abs(sel.y) < 1e-6, `by half metres (${sel.x}, ${sel.y}, ${sel.z})`);
    sel.x = sel.y = sel.z = 0;
    bro.gizmo.setMode('rotate');
    flush();
    drag(turn.y[0], 40, 40);
    assert(Math.abs(sel.turned) > 0.2 && whole(sel.turned, Math.PI / 12), `turned by 15 degrees (${sel.turned * 180 / Math.PI})`);

    // Back to free, and all of them.
    bro.gizmo.configure({ handles: null, snap: null });
    const all = survey('translate');
    assert(names(all) === 'x,xy,xz,y,yz,z', 'null is all of them again');
    drag(all.x[all.x.length >> 1], 33, -7);
    assert(sel.x !== 0 && !whole(sel.x, 0.5), `free again (${sel.x})`);

    const throws = (f, kind) => { try { f(); } catch (e) { return e instanceof kind; } return false; };
    assert(throws(() => bro.gizmo.setMode('move'), TypeError), 'an unknown mode throws');
    assert(throws(() => bro.gizmo.setSpace('screen'), TypeError), 'an unknown space throws');
    assert(throws(() => bro.gizmo.configure({ handles: { translate: ['w'] } }), TypeError), 'an unknown handle throws');
    assert(throws(() => bro.gizmo.configure({ snap: { translate: -1 } }), RangeError), 'a step below nothing throws');
    let heard = '';
    window.onerror = (m) => { heard = String(m); return true; };
    sel.x = sel.y = sel.z = 0;
    bro.gizmo.attach({ ...handlers, translate: () => { throw new Error('from the handler'); } });
    flush();
    drag(all.x[all.x.length >> 1], 30, 0);
    assert(heard.includes('from the handler'), 'what a handler throws is reported: ' + heard);
    window.onerror = null;
    // In daylight, under an atmosphere, handles and unlit meshes are the colours they were given.
    s.setRenderScale(1);
    sel.x = sel.y = sel.z = 0;
    bro.gizmo.attach(handlers);
    bro.gizmo.configure({ handles: { translate: ['x'] } });
    s.createMesh({ mesh: Mesh.box(0.5, 0.5, 0.5), position: [-3, 0, 0], color: '#2060c0', unlit: true });
    s.createLight({ type: 'directional', direction: [-0.5, -0.7, -0.5], intensity: 110000 });
    s.setAtmosphere({ turbidity: 2.2 });
    s.setExposure({ mode: 'auto' });
    mouseMove(5, 5);
    perf.settle();
    const img = s.captureFrame();
    const seen = (x, y, z) => { const p = s.projectLocal(x, y, z), i = 4 * (Math.round(p.y * img.height / 300) * img.width + Math.round(p.x * img.width / 400)); return [...img.data.slice(i, i + 3)]; };
    const near = (a, b) => a.every((v, i) => Math.abs(v - b[i]) <= 3);
    const box = seen(-3, 0, 0), arrow = seen(1.6, 0, 0);
    assert(near(box, [0x20, 0x60, 0xc0]), 'an unlit mesh in daylight: ' + box);
    assert(near(arrow, [231, 76, 60]), 'the x handle in daylight: ' + arrow);
    bro.gizmo.configure({ handles: null });
    bro.gizmo.detach();
}
