// perf.settle says what hides the scene it settled: a loading screen still up.

document.body.innerHTML = '<style>html, body { margin: 0 }</style><canvas id="view" width="200" height="150" style="display: block; width: 200px; height: 150px"></canvas>';
const scn = document.getElementById('view').getContext('scene');
if (scn) {
    scn.createMesh({ mesh: 'box', color: 'white', z: -5 });
    scn.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 0, 2], target: [0, 0, -5], up: [0, 1, 0] });
    const settled = () => { const s = perf.settle({ maxFrames: 1500 }); assert(s.settled, JSON.stringify(s)); return s.coveredBy; };
    assert(settled() === null, 'seen');

    const screen = document.createElement('div');
    screen.id = 'loading';
    screen.style.cssText = 'position: fixed; inset: 0; background: #123; color: #fff';
    screen.innerHTML = '<p style="background: #246">Loading</p>';
    document.body.appendChild(screen);
    assert(settled().includes('loading'), 'the screen, not the words on it');
    screen.style.background = 'rgba(0, 0, 0, 0.3)';
    assert(settled() === null, 'seen through it');
    screen.style.cssText = 'position: fixed; left: 0; top: 0; width: 60px; height: 40px; background: #123';
    assert(settled() === null, 'a panel in a corner');
    screen.remove();
    assert(settled() === null, 'taken down');
}
