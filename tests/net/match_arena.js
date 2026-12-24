// The game that test_timeline_match_net.js, its worker and match_machines.js play: a stack of boxes and one each to push, by the last two bits of an input.
export function makeArena(players = 2) {
    const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
    world.addBox({ mass: 0, position: [0, -0.5, 0], half: [20, 0.5, 20], friction: 0.6 });
    const box = (x, y, mass) => world.addBox({ mass, position: [x, y, 0], half: [0.5, 0.5, 0.5], friction: 0.6 });
    const stack = [0, 1, 2, 3].map((i) => box(0, 0.5 + i * 1.02, 2));
    const own = [-3.5, 3.5, 6].slice(0, players).map((x) => box(x, 0.5, 3));
    const tl = bro.timeline.create();
    tl.trackDynamics('phys', world, [...stack, ...own]);
    let bend = 0;
    const tick = (inputs, frame) => {
        if (frame === bend) world.applyImpulse(stack[1], [0.001, 0, 0]);
        inputs.forEach((v, p) => { const i = v & 3; if (i) world.applyImpulse(own[p], [i === 1 ? 1.8 : i === 2 ? -1.8 : 0, 0, i === 3 ? 1.8 : 0]); });
        world.step(1 / 60, 4);
    };
    return { tl, tick, bendAt: (f) => { bend = f; } };
}

export const pressed = (player, frame) => (Math.floor(frame / (7 + player * 4)) * 7 + player) % 4;
