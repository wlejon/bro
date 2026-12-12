// End-to-end verification test for Milestone 3:
//   1. `bro.dynamics.World.prototype.syncVoxelWorld(vd)` builds generation-tracked per-region
//      static trimesh colliders for `VoxelWorldNode` (floor region + wall region).
//   2. Dynamic rigid-body sphere falls and settles on the voxel floor; a second sphere launched
//      horizontally bounces off the solid voxel wall (`x < 0`).
//   3. Re-calling `syncVoxelWorld(vd)` with no edits hits the O(1) generation cache
//      (`updatedRegions === 0 && unchangedRegions === 2`).
//   4. Tiled `NavMesh` (`dynamicObstacles: true`) reports NO path across the sealed voxel wall.
//   5. Carving a doorway through ONLY the wall region at runtime:
//      - `world.syncVoxelWorld(vd)` rebuilds ONLY the 1 mutated wall region (`updatedRegions === 1, unchangedRegions === 1`)
//        and the launched rigid-body sphere now rolls cleanly through the carved doorway (`x > 2.5`)!
//      - `navMesh.rebuildBounds({ min, max, fromScene: scene })` incrementally rebuilds ONLY the
//        touched Detour tiles (bumping `navMesh.generation`) and `navMesh.findPath` now finds a
//        complete non-partial path straight through the newly carved doorway!
//   6. `world.removeVoxelWorld(vd)` cleanly removes all synced voxel collider bodies.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '64');
canvas.setAttribute('height', '64');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    const vd = bro.voxeldag.createWorld(scene);
    const floorArch = vd.addArchetypeFromBox([0.45, 0.50, 0.45, 1.0], 0);
    const wallArch = vd.addArchetypeFromBox([0.75, 0.45, 0.35, 1.0], 0);

    // Region 1: Walkable voxel floor spanning x:[-8..8], y:[-4..0], z:[-8..8]
    // center [0, -2, 0], voxelSize 0.5, maxDepth 2 -> 8m? Wait: voxelSize 1.0, maxDepth 2 -> 16m cube:
    //   center [0, 4, 0] -> x:[-8..8], y:[-4..12], z:[-8..8], cells are 4m each: iy=0 is y:[-4..0] (top at y=0).
    const floorReg = vd.addRegion({
        center: [0, 4, 0],
        right: [1, 0, 0],
        up: [0, 1, 0],
        forward: [0, 0, 1],
        voxelSize: 1.0,
        maxDepth: 2,
        castShadow: false,
    });
    for (let iz = 0; iz < 4; iz++) {
        for (let ix = 0; ix < 4; ix++) {
            vd.place(floorReg, ix, 0, iz, floorArch, 2); // solid floor y:[-4..0]
        }
    }

    // Region 2: Separate voxel wall region spanning x:[-4..4], y:[0..8], z:[-4..4]
    // center [0, 4, 0], voxelSize 0.5, maxDepth 2 -> 8m cube, cells are 2m each:
    //   ix=1 -> x:[-2..0], ix=2 -> x:[0..2]
    //   Place a solid barrier wall along ix=2 (x:[0..2]), iy=0..2 (y:[0..6]), iz=0..3 (z:[-4..4])
    //   PLUS side barriers so agent cannot walk around inside the floor!
    //   Wait: make the wall span the FULL z:[-8..8] using voxelSize 1.0, maxDepth 2 (center [0, 8, 0] -> y:[0..16], z:[-8..8], x:[-8..8])
    //   Actually, with 4x4x4 cells of 4m each, a 2m-wide wall along x:[0..2] is cleaner with voxelSize 0.5, maxDepth 3 -> 16m cube with 2m cells at depth 3!
    //   Even simpler: voxelSize 1.0, maxDepth 2 -> 16m cube (4m cells), wall at ix=2 (x:[0..4]), iy=0 (y:[0..4]), iz=0..3 (z:[-8..8])!
    //   Carving doorway at iz=1,2 (z:[-4..4], width 8m) or iz=1 (z:[-4..0], width 4m, centered at z=-2)!
    const wallReg = vd.addRegion({
        center: [0, 8, 0],
        right: [1, 0, 0],
        up: [0, 1, 0],
        forward: [0, 0, 1],
        voxelSize: 1.0,
        maxDepth: 2,
        castShadow: false,
    });
    for (let iz = 0; iz < 4; iz++) {
        vd.place(wallReg, 2, 0, iz, wallArch, 2); // full-span wall x:[0..4], y:[0..4], z:[-8..8]
    }

    // 1. Sync voxel world into bro.dynamics.World
    const phys = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    const s0 = phys.syncVoxelWorld(vd, { friction: 0.4, restitution: 0.2 });
    console.log('syncVoxelWorld initial:', JSON.stringify({
        updatedRegions: s0.updatedRegions,
        unchangedRegions: s0.unchangedRegions,
        activeBodies: s0.activeBodies,
        triangles: s0.triangles,
    }));
    assert(s0.updatedRegions === 2, `expected 2 updatedRegions initially, got ${s0.updatedRegions}`);
    assert(s0.unchangedRegions === 0, `expected 0 unchangedRegions initially, got ${s0.unchangedRegions}`);
    assert(s0.activeBodies === 2, `expected 2 active static bodies, got ${s0.activeBodies}`);
    assert(s0.triangles > 10, `expected >10 extracted voxel triangles, got ${s0.triangles}`);

    // O(1) cache hit when unchanged
    const s1 = phys.syncVoxelWorld(vd);
    assert(s1.updatedRegions === 0 && s1.unchangedRegions === 2 && s1.removedRegions === 0,
        `expected O(1) cache hit, got ${JSON.stringify(s1)}`);

    // 2. Drop a dynamic sphere onto the voxel floor and verify it settles around y = radius (0.5)
    const dropBall = phys.addSphere({ radius: 0.5, position: [-4.0, 3.0, -2.0], mass: 2.0, friction: 0.5, restitution: 0.1 });
    for (let i = 0; i < 90; i++) phys.step(1 / 60, 2);
    const dropPose = phys.pose(dropBall);
    console.log('dropBall settled y:', Number(dropPose[1].toFixed(3)));
    assert(dropPose[1] > 0.35 && dropPose[1] < 0.75,
        `dropBall should settle on voxel floor y=0 (center y~0.5), got y=${dropPose[1]}`);

    // Launch a sphere horizontally toward the sealed voxel wall at x = 0..4, z = -2
    const rollBall = phys.addSphere({ radius: 0.5, position: [-3.5, 0.55, -2.0], mass: 2.0, friction: 0.05, restitution: 0.4 });
    phys.setVelocity(rollBall, [8.0, 0.0, 0.0], [0, 0, 0]);
    for (let i = 0; i < 60; i++) phys.step(1 / 60, 2);
    const blockedPose = phys.pose(rollBall);
    console.log('rollBall blocked x:', Number(blockedPose[0].toFixed(3)));
    assert(blockedPose[0] < 0.1,
        `rollBall should be blocked by sealed voxel wall at x=0, got x=${blockedPose[0]}`);

    // 3. Bake tiled NavMesh (`dynamicObstacles: true`, `tileSize: 4.0`) across the voxel scene
    const nav = bro.ai.game.bakeNavMesh({
        fromScene: scene,
        dynamicObstacles: true,
        tileSize: 4.0,
        cellSize: 0.25,
        agentRadius: 0.35,
        agentHeight: 1.8,
        agentMaxClimb: 0.4,
    });
    assert(nav && nav.valid && nav.supportsObstacles, 'expected valid tiled dynamicObstacles NavMesh');
    const gen0 = nav.generation;

    // While wall is sealed across z:[-8..8], no full path can cross from x=-5 to x=+6
    const blockedPath = nav.findPath([-5.0, 0.1, -2.0], [6.0, 0.1, -2.0], { requireFullPath: true });
    console.log('blockedPath before carve:', blockedPath ? `len=${blockedPath.length / 3}` : 'null');
    assert(blockedPath === null, 'expected NO walkable path through sealed voxel wall');

    // 4. Carve a 4m-wide doorway in ONLY the wall region at iz=1 (z:[-4..0], x:[0..4], y:[0..4])!
    vd.clear(wallReg, 2, 0, 1, 2);

    // Incremental dynamics sync: ONLY wallReg rebuilt, floorReg untouched!
    const s2 = phys.syncVoxelWorld(vd, { friction: 0.4, restitution: 0.2 });
    console.log('syncVoxelWorld after carve:', JSON.stringify({
        updatedRegions: s2.updatedRegions,
        unchangedRegions: s2.unchangedRegions,
        removedRegions: s2.removedRegions,
        activeBodies: s2.activeBodies,
    }));
    assert(s2.updatedRegions === 1 && s2.unchangedRegions === 1 && s2.removedRegions === 0,
        `expected 1 updated + 1 unchanged region, got ${JSON.stringify(s2)}`);

    // Re-launch the sphere through the carved doorway at z = -2.0 -> MUST pass cleanly to x > 4.5!
    phys.setPose(rollBall, [-3.5, 0.55, -2.0, 0, 0, 0, 1]);
    phys.setVelocity(rollBall, [10.0, 0.0, 0.0], [0, 0, 0]);
    phys.wake(rollBall);
    for (let i = 0; i < 80; i++) phys.step(1 / 60, 2);
    const passedPose = phys.pose(rollBall);
    console.log('rollBall after carve x:', Number(passedPose[0].toFixed(3)),
        'y:', Number(passedPose[1].toFixed(3)));
    assert(passedPose[0] > 4.5,
        `rollBall should roll straight through carved voxel doorway (x > 4.5), got x=${passedPose[0]}`);
    assert(passedPose[1] > 0.3 && passedPose[1] < 0.85,
        `rollBall should remain supported by voxel floor, got y=${passedPose[1]}`);

    // 5. Incremental tiled NavMesh rebuild covering ONLY the carved doorway AABB!
    const rebuiltTiles = nav.rebuildBounds({
        min: [-0.5, -1.0, -4.5],
        max: [4.5, 4.5, 0.5],
        fromScene: scene,
    });
    console.log('nav.rebuildBounds:', JSON.stringify({
        rebuiltTiles,
        genBefore: gen0,
        genAfter: nav.generation,
    }));
    assert(rebuiltTiles > 0 && rebuiltTiles < 16,
        `expected localized subset of tiles rebuilt (1..15), got ${rebuiltTiles}`);
    assert(nav.generation > gen0, 'nav.generation must increment after rebuildBounds');

    const openPath = nav.findPath([-5.0, 0.1, -2.0], [6.0, 0.1, -2.0], { requireFullPath: true });
    console.log('openPath after rebuildBounds:', openPath ? `len=${openPath.length / 3} partial=${openPath.partial}` : 'null');
    assert(openPath !== null && openPath.length >= 6 && openPath.partial === false,
        'expected complete walkable path through newly carved doorway after rebuildBounds');

    // 6. Clean removal via removeVoxelWorld
    const removedCount = phys.removeVoxelWorld(vd);
    assert(removedCount === 2, `expected removeVoxelWorld to remove 2 bodies, got ${removedCount}`);
    const removedAgain = phys.removeVoxelWorld(vd);
    assert(removedAgain === 0, `second removeVoxelWorld should remove 0, got ${removedAgain}`);
    phys.destroy();

    console.log('PASS: test_voxel_dynamics_and_incremental_nav');
}
