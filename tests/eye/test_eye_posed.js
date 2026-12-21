// bro.eye sees a skinned mesh where its bones have it, not where it was built.
function assert(cond, msg) {
  if (!cond) throw new Error("FAIL: " + msg);
}
const near = (a, b, e = 0.02) => Math.abs(a - b) < e;

if (bro.scene && bro.scene.createGraph) {
  const scene = bro.scene.createGraph(320, 240);
  scene.setAmbient(0.4, 0.4, 0.4);
  const sun = scene.createLight({ name: "Key", type: "directional", color: [1, 1, 1], intensity: 2.5 });
  sun.setDirection(-0.5, -0.7, -0.5);
  scene.camera.setPosition(3, 1.5, 6);
  scene.camera.lookAt(3, 0.5, 0);

  // A bar 1 m long on one bone, posed 3 m along X.
  const mesh = bro.mesh.box(1, 0.4, 0.4), n = mesh.positions.length / 3;
  const boneWeights = new Float32Array(4 * n), boneIndices = new Uint32Array(4 * n);
  for (let i = 0; i < n; i++) boneWeights[4 * i] = 1;
  const inverseBindMatrices = new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]);
  const skin = new bro.rigging.SkinData({ boneWeights, boneIndices, inverseBindMatrices, boneCount: 1 });
  const bar = scene.createSkinnedMesh({ name: "Bar", mesh, skin, color: [0.9, 0.3, 0.1] });
  const pose = (x, y, turn = 0) => {
    const c = Math.cos(turn), s = Math.sin(turn);
    bar.setSkinningMatrices(new Float32Array([c, s, 0, 0, -s, c, 0, 0, 0, 0, 1, 0, x, y, 0, 1]));
  };
  scene.createMesh({ name: "Post", mesh: bro.mesh.box(0.3, 2, 0.3) }).setPosition(6, 0.5, 0);

  pose(3, 0.5);
  const seen = bro.eye.closeup(scene, { target: "Bar", angles: ["front"], sheetWidth: 256, sheetHeight: 256 });
  assert(near(seen.targets[0].center[0], 3) && near(seen.targets[0].center[1], 0.5), "closeup aims at the pose: " + seen.targets[0].center);

  // Stood on end, it is as tall as it was long.
  pose(3, 0.5, Math.PI / 2);
  const tall = bro.eye.closeup(scene, { target: "Bar", angles: ["front"], sheetWidth: 256, sheetHeight: 256 });
  assert(near(tall.targets[0].extent[1], 1) && near(tall.targets[0].extent[0], 0.4), "its bounds turn with it: " + tall.targets[0].extent);

  const form = bro.eye.form(scene, { focus: "Bar", render: false });
  assert(near(form.mass.boundsMin[0], 2.8) && near(form.mass.boundsMax[1], 1), "form measures the pose: " + form.mass.boundsMin);

  // Its bones alone carry it into the post and out again.
  const hit = bro.eye.clearance(scene, { steps: 3, stepFn: (k) => pose([3, 5.6, 3][k], 0.5) });
  assert(hit.dynamicCollisionCount === 1 && hit.worstPoseIndex === 1, "clearance finds it in the post: " + JSON.stringify(hit.collisions));
  assert(bro.eye.clearance(scene, { steps: 3, stepFn: (k) => pose(3 + 0.1 * k, 0.5) }).ok, "and clear of it elsewhere");

  const way = bro.eye.trace(scene, { steps: 5, stepFn: (k) => pose(k, 0.5) });
  assert(way.tracks.some((t) => t.name === "Bar" && near(t.endPos[0], 4)), "trace follows it: " + JSON.stringify(way.tracks));
}
console.log("PASS");
