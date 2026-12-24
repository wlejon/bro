// bro.dynamics' water: what floats in it, how deep and which way up, how it is slowed, turned and
// carried, all by its shape; waves; and thin things in it. The rest of bro.dynamics is in
// docs/dynamics-api.js. All methods below live on `World` (`bro.dynamics.createWorld()`).

class World {
    /**
     * Water everywhere below `height` (m, 0), `density` kg/m^3 (1000), running at `flow` (m/s, still),
     * with `waves` on it (none; 64 at most); null: none. Call it each frame for a tide or a surge.
     *
     * A body in it is pressed on, over each part of its skin that is under, by how deep that is. So it
     * floats when it weighs less than the water it takes the place of (`mass` over its volume, against
     * `density`), at that depth, and it rights itself, lies down or turns over as its shape and the
     * place of its weight have it. And each part drags by how it meets the water: a flat side much, an
     * edge or a slope little, and what is aslant to the water is pushed across it, so that a keel holds a
     * course, a turned rudder turns, a fin steadies. No coefficients: make the shape. Skins are the body's
     * own shapes, or what `setSkin` gives.
     *
     * A wave is { length, height, toward, phase }: metres from crest to crest (10), metres from trough to
     * crest (0.5), the way it goes [x, z] ([1, 0]), radians (0). It goes as fast as its length has it (1.25
     * times the root of the length, in m/s), and the water in it rides round, less the deeper: what floats
     * rides on it, a boat longer than it goes through it. A sea is some three to ten, of several lengths,
     * the longer the higher, all within some 40 degrees of one way; one more than a seventh as high as
     * it is long would break. What waves stand where depends on the world's time alone; draw them
     * with `waterMesh`.
     *
     * Thin things (`addThin`) float or sink by their `density`, slowly, and go with the water: rope and
     * cloth sink, weed and plastic rope rise and lie on it, what is held stands or streams in the current.
     *
     * What is open at the top (`setSkin`: a boat) fills where its rim goes under, as fast as water runs over
     * so much of it so deep, and may sink of it; see `waterIn`.
     *
     * With `wakes` what moves in it makes waves: a bow wave and a wake, rings about what falls in or bobs. They
     * go on by themselves, lift what else floats, are in `waterHeight` and `waterMesh`, and what makes them is
     * slowed by it. They are worked out on a square of the sea, `size` m wide (64) in cells `cell` m wide
     * (0.25), made up to 16, 32 ... 1024 of them a side; about `at` [x, z] ([0, 0]), or going along with the body `follow`.
     * They die away in its outer eighth. A hull wants some 4 cells to its width or more, and a `waterMesh`
     * `cell` no longer than twice this one. A step costs 1 ms more for 256 cells a side, 3.5 for 512, 15 for 1024. A
     * hull then has a speed it hardly gets past, about 1.25 times the root of its length in m/s, and one under sail
     * is a third slower than without `wakes`. Waves do not turn back at a shore or at a body, nor break. In
     * it nothing sleeps.
     *
     * Not in it: a body takes no lee from another. In the air a body is not dragged; a sail
     * or a flag is an `addThin` in wind.
     *
     * What floats costs about 5 microseconds a step (a box) to 100 (a hull of 1000 faces). In still water
     * it sleeps once it lies as the water would have it; on waves or a current it does not.
     *
     * @param {{height?: number, density?: number, flow?: number[],
     *          waves?: {length?: number, height?: number, toward?: number[], phase?: number}[],
     *          wakes?: {size?: number, cell?: number, at?: number[], follow?: number}}|null} water
     *
     * @example
     * w.setWater({ height: 0, waves: [{ length: 14, height: 0.5, toward: [-1, 0.3] }, { length: 6, height: 0.2, toward: [-1, -0.3] }] });
     * const raft = w.addBox({ position: [0, 0.2, 0], half: [1, 0.15, 1], mass: 500 });   // 12.5 cm of its 30 under
     *
     * @example
     * const weed = w.addThin({ points, triangles, radius: 0.0008, mass: 0.05, bend: 3e-4, density: 940 });
     * for (const foot of [0, 1, 2]) weed.hold(foot);       // it stands on the bottom, and leans
     */
    setWater(water) {}

    /** How high the water stands at x, z now, waves and all (m); -Infinity without any. @returns {number} */
    waterHeight(x, z) {}

    /**
     * The water's surface to draw as it is now: `{ positions, normals, indices }` for a mesh node (as
     * `createMesh({ mesh })` and `updateMesh` take it), in the world's space. A square about `size` m wide
     * (200) round `at` [x, z] ([0, 0]). Its edges are about `cell` m long (0.3) near `at` and near open hulls and
     * longer the farther off, 5 % of how far, so a sea of 2 km has little more to it than one of 200 m; waves
     * too short for the faces they lie on fade out there. Put `at` under what the camera looks at, or the
     * camera. The faces keep their places in the world as `at` moves.
     *
     * It has a hole where the inside of an open skin is (`setSkin`: a boat), to its side exactly, so no
     * sea stands in the boat, and the water it holds (`waterIn`) lies in there. Draw that hull with both its sides, or with an inner one. Closed bodies stand
     * in it as they are.
     *
     * With `scene.setAtmosphere({ groundWater: true, groundAlbedo: [0.02, 0.06, 0.07] })` what lies past its end and
     * what its waves mirror under the horizon is water as well.
     *
     * @param {{at?: number[], size?: number, cell?: number}} [options]
     * @returns {{positions: Float32Array, normals: Float32Array, indices: Uint32Array}}
     *
     * @example
     * const sea = scene.createMesh({ mesh: w.waterMesh({ at: [x, z], size: 1000 }), color: [0.015, 0.06, 0.075, 1], roughness: 0.08 });
     * // each frame, after w.step():
     * sea.updateMesh(w.waterMesh({ at: [x, z], size: 1000 }));
     */
    waterMesh(options) {}

    /**
     * How much water a body with an open skin holds, m^3. It came in over the rim, or by `setWaterIn`; it lies
     * level in there, weighs on the side it lies on (so a boat with some in it rolls more, and may go
     * over), and runs out over whatever of the rim is lower than it stands. Over the highest of the rim it does not
     * rise: turned over, a hull keeps its air. 0 for what is not open, and without `setWater`
     * it neither runs nor weighs.
     * @param {number} body @returns {number}
     */
    waterIn(body) {}

    /**
     * So much water in it, m^3: to bail it out, for rain, or for a leak (a little more each step). More than it can
     * hold runs off. Throws when the body has no open skin.
     * @param {number} body @param {number} volume
     */
    setWaterIn(body, volume) {}

    /**
     * How high it stands at many places, [x, z, x, z, ...].
     * @param {number[]|Float32Array} places @returns {Float32Array}
     */
    waterHeights(places) {}

    /**
     * What of a body meets the water, when that is not what it collides with: faces in the body's space,
     * `{ positions, indices }` as a mesh has them. Closed, or open at the top as a boat is: the
     * air in it then floats it. Open edges within
     * 0.5 % of its size of each other, as where two sides meet at a stem, are taken as joined; any wider
     * gap under water lets it in. Add keel and rudder to it as closed plates (they may go through the hull).
     * Which way round the faces go does not matter, so long as they all go one way. null: its shapes again.
     *
     * A boat is this and its weight. The body: an `addCompound` of a few boxes, for what it bumps into and
     * where its weight is (heavy and low: ballast in the keel is what rights it). The skin: its hull. A rudder:
     * a thin box of its own (`mask: 0`) on a `hinge` with a motor. A sail: an `addThin` held along the
     * mast to the hull and along its foot to a boom, a light box on a hinge whose `lower` and
     * `upper` are how far the sheet lets it out: 0.2 rad close to the wind, 0.7 across it, 1.4 before it.
     * A 4 m one of 236 kg with 4 m^2 of sail makes in a wind of 5 m/s about 1.2 m/s at 45 degrees to it,
     * 1.8 across it, 2 with it behind, and none at 20 (on water without `wakes`).
     *
     * Throws when the faces hold no room.
     * @param {number} body @param {{positions: number[]|Float32Array, indices: number[]|Int32Array|Uint32Array}|null} mesh
     *
     * @example
     * const boat = w.addCompound({ parts: [{ half: [1.6, 0.05, 0.45], mass: 95 }, { center: [0, -1, 0], half: [0.4, 0.05, 0.05], mass: 120 }] });
     * w.setSkin(boat, { positions: hull.positions, indices: hull.indices });
     */
    setSkin(body, mesh) {}
}
