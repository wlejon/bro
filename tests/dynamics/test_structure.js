// A structure stands with no bodies, is met as a wall by what comes near, breaks where
// it is struck with enough, and what is left without a way to the ground falls.

const idle = (w, n) => { for (let i = 0; i < n; i++) w.step(1 / 60); };

// --- a wall on a footing -------------------------------------------------------------
{
    const w = bro.dynamics.createWorld();
    w.addBox({ half: [60, 0.5, 60], position: [0, -1.3, 0], mass: 0 });
    const wall = w.addStructure({
        members: [
            { center: [0, -0.4, 0], half: [7, 0.4, 0.6], anchored: true },
            { center: [0, 4.8, 0], half: [6, 4.8, 0.15] },
        ],
        ties: [[0, 1]],
    });
    const built = wall.counts;
    assert(built.cells === 92, 'a 12 x 9.6 m wall in 1.2 m cells, and its footing: ' + built.cells);
    assert(wall.cells.length === 92 * 12, 'twelve numbers a cell');
    idle(w, 30);
    assert(wall.counts.standing === 92 && w.counts.bodies === 1, 'standing costs no bodies: ' + w.counts.bodies);

    // It has no bodies, yet the world's ray meets what stands, as the structure's own does.
    const seen = wall.raycast([2, 5, 10], [0, 0, -1], 50);
    assert(seen && Math.abs(seen.distance - 9.85) < 0.01 && seen.normal[2] > 0.99, 'the wall is 9.85 m off, facing the ray: ' + JSON.stringify(seen));
    assert(wall.cells[seen.cell * 12] === 1, 'and the cell is one of the wall');
    const wh = w.raycast([2, 5, 10], [0, 0, -1], 50);
    assert(wh && wh.structure === wall.id && wh.cell === seen.cell && wh.body === -1 && Math.abs(wh.distance - seen.distance) < 1e-3,
        "the world's ray meets the same standing cell: " + JSON.stringify(wh));
    assert(w.counts.bodies === 1, 'and gives it no body for that: ' + w.counts.bodies);
    // A capsule moved at the wall stops at its face (its members held for the query).
    const cap = { a: [0, 0.4, 0], b: [0, 1.4, 0], radius: 0.4 };
    const mv = w.moveCapsule([2, 1, 3], cap, [0, 0, -5]);
    assert(mv.position[2] > 0.15 + 0.4 - 0.05, 'a capsule moved into the wall stops at its face: ' + JSON.stringify(mv.position));
    idle(w, 40);
    assert(w.counts.bodies === 1, 'and its members let go once nothing is near: ' + w.counts.bodies);
    assert(Math.abs(seen.center[2]) < 1e-4 && Math.abs(seen.point[2] - 0.15) < 0.01, 'the cell built about the wall\'s middle: ' + JSON.stringify(seen.center));
    assert(Math.hypot(...seen.bent) < 1e-6, 'and not bent: ' + JSON.stringify(seen.bent));
    assert(Math.abs(seen.point[0] - seen.center[0]) <= 0.61 && Math.abs(seen.point[1] - seen.center[1]) <= 0.61, 'the hit is on that cell');
    assert(wall.raycast([2, 30, 10], [0, 0, -1], 50) === null, 'a ray over it misses');

    // Something slow is stopped by it, and it is none the worse.
    const slow = w.addSphere({ radius: 0.4, position: [-3, 3, 3], mass: 50, velocity: [0, 0, -3] });
    idle(w, 90);
    assert(w.pose(slow)[2] > 0.5, 'the slow ball stayed on its side: z ' + w.pose(slow)[2].toFixed(2));
    assert(wall.counts.standing === 92, 'and broke nothing');
    assert(wall.counts.held > 0, 'the wall had a body while the ball was there');

    // Five tonnes at 40 m/s go through, slower, with what they knocked out.
    const shot = w.addSphere({ radius: 0.5, position: [2, 5, 10], mass: 5000, velocity: [0, 0, -40] });
    let movedRows = 0;
    const bare = new Map();
    for (let i = 0; i < 60; i++) {
        w.step(1 / 60);
        movedRows = Math.max(movedRows, wall.moved().length / 8);
        const b = wall.bared();
        for (let k = 0; k < b.length; k += 2) bare.set(b[k], b[k + 1]);
    }
    // Every cell a neighbour parted from is told of, with the faces that left bare: the
    // wall is one cell thick along z, so nothing of it is bare on a z face.
    let standingBare = 0;
    const st = wall.state();
    for (const [cell, faces] of bare) {
        assert(faces > 0 && (wall.cells[cell * 12] !== 1 || (faces & 0x30) === 0), 'cell ' + cell + ' bare on ' + faces);
        if (st[cell] === -1) standingBare++;
    }
    assert(bare.size > 0 && standingBare > 0, 'the rim of the hole is bare: ' + standingBare + ' standing cells of ' + bare.size);
    const c = wall.counts;
    assert(c.standing < 92 && c.standing > 80, 'a hole, not the wall: ' + c.standing + ' standing');
    assert(c.pieces >= 1 && movedRows >= 1, 'what came out is loose: ' + c.pieces + ' bodies');
    assert(w.pose(shot)[2] < -1, 'the shot went through: z ' + w.pose(shot)[2].toFixed(2));
    const v = w.velocity(shot);
    // (What tearing the plug took: a light wall that gives 2 cm takes a fifth of it.)
    assert(Math.hypot(v[0], v[1], v[2]) < 38, 'and it cost it: ' + Math.hypot(v[0], v[1], v[2]).toFixed(1) + ' m/s');
    const state = wall.state();
    let loose = 0;
    for (let i = 0; i < state.length; i++) if (state[i] >= 0) loose++;
    assert(loose === 92 - c.standing, 'state names the loose cells: ' + loose);
    const p = wall.pieces();
    assert(p.length === c.pieces * 4 && wall.pieceCells(p[0]).length === p[1], 'pieces and their cells agree');
    assert(p[3] >= 0 && Number.isFinite(p[3]), 'and how far each has come: ' + p[3]);

    // A loose body dropped is gone, and its cells with it.
    wall.drop(p[0]);
    assert(!w.hasBody(p[0]) || wall.pieceCells(p[0]).length === 0, 'dropped');
    assert(wall.counts.pieces === c.pieces - 1, 'one piece fewer');
    wall.destroy();
    idle(w, 2);
    w.destroy();
}

// --- a blow it bends under -----------------------------------------------------------
{
    // A wall that gives 30 cm, struck with less than tears it: it dents, the step it is
    // met, keeps every cell, and stops the ball; the dent is kept for a picture to bend by.
    const w = bro.dynamics.createWorld();
    w.addBox({ half: [60, 0.5, 60], position: [0, -1.3, 0], mass: 0 });
    const wall = w.addStructure({
        members: [
            { center: [0, -0.4, 0], half: [7, 0.4, 0.6], anchored: true },
            { center: [0, 4.8, 0], half: [6, 4.8, 0.15], mass: 30000, sigma: 3e7, give: 0.3 },
        ],
        ties: [[0, 1]],
    });
    idle(w, 10);
    const ball = w.addSphere({ radius: 0.4, position: [0, 5, 3], mass: 2000, velocity: [0, 0, -20] });
    let bentRows = 0, dentStep = -1, sawHit = false;
    for (let i = 0; i < 60; i++) {
        w.step(1 / 60);
        const st = wall.state(), mv = wall.moved();
        for (let k = 0; k < mv.length; k += 8) if (st[mv[k]] === -1) bentRows++;
        if (dentStep < 0 && wall.counts.dented > 0) dentStep = i;
        const h = w.hits();
        for (let k = 0; k < h.length; k += 9) if (h[k] === ball || h[k + 1] === ball) sawHit = true;
    }
    const c = wall.counts;
    assert(c.standing === 92 && c.pieces === 0, 'it bent and kept every cell: ' + c.standing + ' standing, ' + c.pieces + ' loose');
    assert(c.dented > 0.02 && c.bent > 0, 'dented ' + c.dented.toFixed(3) + ' m, ' + c.bent + ' cells bent');
    assert(bentRows > 0, 'the bent cells were told of as they moved');
    assert(sawHit, 'and the blow the dent spent was a hit');
    assert(w.pose(ball)[2] > 0, 'the ball stayed on its side: z ' + w.pose(ball)[2].toFixed(2));
    const d = wall.dents();
    assert(d.length >= 8 && d.length % 8 === 0, 'the dent is kept: ' + d.length / 8);
    assert(d[6] < -0.99 && d[7] > 0 && d[7] <= c.dented + 1e-4, 'along the way the ball went: ' + Array.from(d.slice(0, 8)).map((x) => x.toFixed(2)));
    assert(wall.dents(d.length / 8).length === 0, 'and dents(n) gives only those after the first n');
    w.destroy();
}

// --- struck and pressed by what has no body ------------------------------------------
{
    // A walker's foot is not a body: strike() is its blow, dented as a body's would be,
    // and press() its weight, sent to the ground with the rest.
    const w = bro.dynamics.createWorld();
    w.addBox({ half: [60, 0.5, 60], position: [0, -1.3, 0], mass: 0 });
    const wall = w.addStructure({
        members: [
            { center: [0, -0.4, 0], half: [7, 0.4, 0.6], anchored: true },
            { center: [0, 4.8, 0], half: [6, 4.8, 0.15], mass: 30000, sigma: 3e7, give: 0.3 },
        ],
        ties: [[0, 1]],
    });
    idle(w, 10);
    assert(wall.strike([0, 5, 0.15], [0, 0, -0.2], 2000, 0.8) === 0, 'a touch does nothing');
    assert(wall.strike([0, 5, 0.15], [0, 0, -1.5], 50, 0.8) === 0, 'nor a blow too light for it');
    assert(wall.strike([0, 5, 40], [0, 0, -20], 2000, 0.8) === 0, 'nor one where it is not');
    const depth = wall.strike([0, 5, 0.15], [0, 0, -20], 2000, 0.8);
    assert(depth > 0.02 && depth <= 0.3 + 1e-4, 'a hard blow dents it: ' + depth.toFixed(3) + ' m');
    const d = wall.dents();
    assert(d.length === 8 && d[6] < -0.99, 'the dent is kept, along the blow: ' + Array.from(d).map((x) => x.toFixed(2)));
    assert(wall.counts.standing === 92 && wall.counts.pieces === 0, 'and every cell stands');

    const cell = wall.press([0, 9.6, 0], [0, -2e5, 0], 1 / 60);
    assert(cell >= 0 && wall.cells[cell * 12] === 1, 'a press on its top is on a cell of the wall: ' + cell);
    assert(wall.press([0, 30, 0], [0, -2e5, 0], 1 / 60) === -1, 'one over it is on none');
    for (let i = 0; i < 30; i++) { wall.press([0, 9.6, 0], [0, -2e5, 0], 1 / 60); w.step(1 / 60); }
    assert(wall.counts.standing === 92, 'twenty tonnes on it, it stands: ' + wall.counts.standing);
    w.destroy();
}

// --- a blow held to a breadth tears what a free one only dents ------------------------
{
    const make = () => {
        const w = bro.dynamics.createWorld();
        w.addBox({ half: [60, 0.5, 60], position: [0, -1.3, 0], mass: 0 });
        const wall = w.addStructure({
            members: [
                { center: [0, -0.4, 0], half: [13, 0.4, 0.6], anchored: true },
                { center: [0, 6, 0], half: [12, 6, 0.15], mass: 60000, sigma: 3e7, give: 0.3 },
            ],
            ties: [[0, 1]],
        });
        idle(w, 10);
        return { w, wall };
    };
    const blow = [0, 0, -60], mass = 10000;
    const free = make();
    const dFree = free.wall.strike([0, 6, 0.15], blow, mass, 1);
    for (let i = 0; i < 10; i++) free.w.step(1 / 60);
    const held = make();
    const dHeld = held.wall.strike([0, 6, 0.15], blow, mass, 1, 2);
    for (let i = 0; i < 10; i++) held.w.step(1 / 60);
    assert(dFree > 0 && free.wall.counts.pieces === 0, 'a free blow dents the wall broad and tears nothing: ' + dFree.toFixed(3));
    assert(held.wall.counts.pieces > 0, 'the same blow held to 2 m tears through it: ' + held.wall.counts.pieces + ' pieces');
    free.w.destroy();
    held.w.destroy();

    // A small blow held to a metre breaks out the cell it meets, and what it tore goes on
    // with what the dent left of the blow: out of the hole, not standing in it.
    const w = bro.dynamics.createWorld();
    w.addBox({ half: [60, 0.5, 60], position: [0, -1.3, 0], mass: 0 });
    const wall = w.addStructure({
        chunk: 2,
        members: [
            { center: [0, -0.4, 0], half: [13, 0.4, 0.6], anchored: true },
            { center: [0, 6, 0], half: [12, 6, 0.15], mass: 60000 },
        ],
        ties: [[0, 1]],
    });
    idle(w, 10);
    const all = wall.counts.standing;
    wall.strike([0, 1, 0.15], [0, 0, -60], 1000, 0.4, 1);
    idle(w, 20);
    const p = wall.pieces();
    assert(all - wall.counts.standing <= 2 && p.length === 4, 'one window broken out: ' + (all - wall.counts.standing) + ' cells, ' + p.length / 4 + ' pieces');
    assert(p[3] > 5, 'and it goes on through: ' + p[3].toFixed(2) + ' m');
    w.destroy();
}

// --- a window opened: its pane gone, the wall about it whole -------------------------
{
    const w = bro.dynamics.createWorld();
    w.addBox({ half: [60, 0.5, 60], position: [0, -1.3, 0], mass: 0 });
    const wall = w.addStructure({
        chunk: 2,
        members: [
            { center: [0, -0.4, 0], half: [13, 0.4, 0.6], anchored: true },
            { center: [0, 6, 0], half: [12, 6, 0.15], mass: 60000 },
        ],
        ties: [[0, 1]],
    });
    idle(w, 10);
    const all = wall.counts.standing;
    // A 1.4 x 1.6 m window at (1, 4.5), through the wall's thickness and a little past.
    assert(wall.open(1, [-6, 3, 0], [0.5, 0.5, 0.5]) === true, 'an opening in the member');
    assert(wall.open(9, [0, 0, 0], [1, 1, 1]) === false, 'none in a member that is not');
    assert(wall.open(1, [40, 0, 0], [1, 1, 1]) === false, 'none off it');
    assert(wall.openings().length === 7, 'one kept: ' + wall.openings().length / 7);
    wall.open(1, [1, -1.5, 0], [0.7, 0.8, 0.3]);
    assert(wall.raycast([1, 4.5, 5], [0, 0, -1], 20) === null, 'a ray through the window meets nothing');
    assert(wall.raycast([-1, 4.5, 5], [0, 0, -1], 20) !== null, 'one beside it meets the wall');
    assert(wall.raycast([1, 0.5, 5], [0, 0, -1], 20) !== null, 'and one under it');
    const through = w.addSphere({ radius: 0.3, position: [1, 4.6, 1], mass: 20, velocity: [0, 0, -8] });
    const beside = w.addSphere({ radius: 0.3, position: [-2.5, 4.6, 1], mass: 20, velocity: [0, 0, -8] });
    idle(w, 90);
    assert(w.pose(through)[2] < -1, 'a ball through the window goes in: z ' + w.pose(through)[2].toFixed(2));
    assert(w.pose(beside)[2] > 0, 'one at the wall beside it is stopped: z ' + w.pose(beside)[2].toFixed(2));
    assert(wall.counts.standing === all, 'and the wall is whole: ' + wall.counts.standing + ' of ' + all);
    w.destroy();
}

// --- a slab on four columns ----------------------------------------------------------
{
    const w = bro.dynamics.createWorld();
    w.addBox({ half: [60, 0.5, 60], position: [0, -1.3, 0], mass: 0 });
    const members = [{ center: [0, -0.4, 0], half: [5, 0.4, 5], anchored: true }];
    const ties = [];
    for (const [x, z] of [[-3, -3], [3, -3], [-3, 3], [3, 3]]) {
        members.push({ center: [x, 1.8, z], half: [0.25, 1.8, 0.25] });
        ties.push([0, members.length - 1], [members.length - 1, 5]);
    }
    members.push({ center: [0, 3.75, 0], half: [4, 0.15, 4] });
    const table = w.addStructure({ members, ties });
    const all = table.counts.cells;
    idle(w, 30);
    assert(table.counts.standing === all, 'the table stands: ' + table.counts.standing + ' of ' + all);

    // Both columns of one side go; the slab reaches too far from the two left and comes down.
    w.addSphere({ radius: 0.6, position: [-3, 1.8, 10], mass: 5000, velocity: [0, 0, -40] });
    idle(w, 240);
    const slab = table.cells;
    const state = table.state();
    let up = 0, cells = 0;
    for (let i = 0; i < state.length; i++) {
        if (slab[i * 12] !== 5) continue;
        cells++;
        if (state[i] === -1) up++;
    }
    assert(up < cells, 'slab cells came down: ' + (cells - up) + ' of ' + cells);
    w.destroy();
}

// --- a budget on loose bodies takes nothing out of its place ------------------------
{
    // The same wall, three loose bodies its budget, struck through hard: what the
    // blow cannot make a body of stands, and the budget takes out only pieces come
    // a metre or more from where they stood, never one in its place. (Strong
    // enough to hang over its hole and not be crushed, so a cell gone could only
    // be the budget's doing.)
    const w = bro.dynamics.createWorld();
    w.addBox({ half: [60, 0.5, 60], position: [0, -1.3, 0], mass: 0 });
    const wall = w.addStructure({
        members: [
            { center: [0, -0.4, 0], half: [7, 0.4, 0.6], anchored: true },
            { center: [0, 4.8, 0], half: [6, 4.8, 0.15], crush: 1e12, sigma: 3e8 },
        ],
        ties: [[0, 1]],
        maxPieces: 3,
    });
    idle(w, 10);
    // (More than the whole wall bent takes, so it is punched through.)
    w.addSphere({ radius: 0.5, position: [0, 5, 10], mass: 60000, velocity: [0, 0, -80] });
    let lost = 0, inPlace = 0, most = 0;
    for (let i = 0; i < 30; i++) {
        // How far the body each cell is in has come, as the step starts.
        const st = wall.state(), ps = wall.pieces(), away = new Map();
        for (let k = 0; k < ps.length; k += 4) away.set(ps[k], ps[k + 3]);
        w.step(1 / 60);
        for (const cell of wall.crushed()) {
            lost++;
            if (!(st[cell] >= 0 && away.get(st[cell]) >= 1)) inPlace++;
        }
        most = Math.max(most, wall.counts.pieces);
    }
    assert(wall.counts.standing < 92, 'it broke: ' + wall.counts.standing + ' standing');
    assert(most <= 3, 'within its budget: at most ' + most + ' loose bodies');
    assert(inPlace === 0, 'and took out nothing in its place: ' + inPlace + ' of ' + lost + ' cells taken');
    w.destroy();
}

// --- planned ahead ---------------------------------------------------------------------
// A plan is cut on a thread of its own; adopted, it is the structure addStructure makes
// from the description, here and now. Planned under other gravity, it is weighed again
// under the world's, and stands and breaks as the other does.
{
    const desc = {
        members: [
            { center: [0, -0.4, 0], half: [7, 0.4, 0.6], anchored: true },
            { center: [0, 4.8, 0], half: [6, 4.8, 0.15] },
        ],
        ties: [[0, 1]],
    };
    const plan = bro.dynamics.planStructure(desc);
    const sideways = bro.dynamics.planStructure(desc, { gravity: [9.81, 0, 0] });
    assert(typeof plan.ready === 'boolean', 'a plan says whether it is made');
    assert(plan.cells.length === 92 * 12, 'its cells, waited for: ' + plan.cells.length / 12);
    assert(plan.ready, 'and made once they are read');

    const run = (made) => {
        const w = bro.dynamics.createWorld();
        w.addBox({ half: [60, 0.5, 60], position: [0, -1.3, 0], mass: 0 });
        const wall = made(w);
        idle(w, 10);
        w.addSphere({ radius: 0.5, position: [2, 5, 10], mass: 5000, velocity: [0, 0, -40] });
        idle(w, 60);
        const out = { cells: Array.from(wall.cells), standing: wall.counts.standing, state: Array.from(wall.state()) };
        w.destroy();
        return out;
    };
    const now = run((w) => w.addStructure(desc));
    const ahead = run((w) => w.addStructure(plan));
    const turned = run((w) => w.addStructure(sideways));
    assert(JSON.stringify(ahead.cells) === JSON.stringify(now.cells), 'the plan\'s cells are the structure\'s');
    assert(now.standing < 92 && JSON.stringify(ahead.state) === JSON.stringify(now.state),
        'planned ahead, it breaks as one made now: ' + ahead.standing + ' and ' + now.standing + ' standing');
    assert(JSON.stringify(turned.state) === JSON.stringify(now.state),
        'and planned under other gravity, as one made in the world: ' + turned.standing + ' standing');
    // A plan is adopted by as many worlds as want it.
    const twice = run((w) => w.addStructure(plan));
    assert(JSON.stringify(twice.state) === JSON.stringify(now.state), 'and adopted again, the same');

    let threw = false;
    try { bro.dynamics.planStructure({ members: [{ center: [0, 0, 0], half: [0, 1, 1] }] }); } catch (e) {
        threw = /planStructure: member 0: half/.test(String(e));
    }
    assert(threw, 'a bad description throws as it is planned, by name');
}

// --- the same blow slow and heavy, and fast and light ------------------------------------
// 2 MJ at a 0.3 m wall: 10 t at 20 m/s crumples it and stays; 100 kg at 200 m/s is through
// before the dent can spread (dentWidestAt) and punches a hole.
{
    const blow = (mass, speed) => {
        const w = bro.dynamics.createWorld();
        w.addBox({ position: [0, -1, 0], half: [50, 1, 50], mass: 0 });
        const wall = w.addStructure({
            chunk: 1.0,
            members: [
                { center: [0, -0.4, 0], half: [12, 0.4, 0.6], anchored: true },
                { center: [0, 6, 0], half: [11, 6, 0.15], sigma: 2e6, give: 0.4 },
            ],
            ties: [[0, 1]],
        });
        const b = w.addSphere({ radius: 0.5, position: [0, 5, 4], mass });
        w.setVelocity(b, [0, 0, -speed]);
        idle(w, 90);
        const d = wall.dents(0);
        let reach = 0;
        for (let k = 0; k < d.length; k += 8) reach = Math.max(reach, d[k + 3]);
        const out = { pieces: wall.counts.pieces, reach, z: w.pose(b)[2] };
        w.destroy();
        return out;
    };
    const slow = blow(10000, 20), fast = blow(100, 200);
    assert(slow.pieces === 0 && slow.z > -1, 'slow and heavy, it dents and holds: ' + JSON.stringify(slow));
    assert(fast.pieces > 0 && fast.z < -1 && fast.reach < slow.reach, 'fast and light, a narrower dent and through: ' + JSON.stringify(fast));
}

console.log('test_structure: PASS');
