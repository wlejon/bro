// The critics draw a scene's albedo, roughness and ids to read them. What they
// leave drawn is the scene itself: a capture or a screenshot straight after
// shows it, not the last of those views.
const canvas = document.createElement('canvas');
canvas.style.cssText = 'display:block;width:320px;height:240px';
document.body.append(canvas);
flush();
const scene = canvas.getContext('scene');
(() => {
  if (!scene) { missingGpuContext('scene'); return; }
  scene.setTemporalAA(false);
  scene.setExposure({ mode: 'fixed', ev: 0 });
  scene.setAmbient({ color: [0.35, 0.35, 0.38], intensity: 1 });
  scene.createLight({ type: 'directional', direction: [-0.5, -0.7, -0.5], intensity: 2.5 });
  scene.setCamera({ fov: 45, near: 0.1, far: 100, position: [0, 2.2, 6], target: [0, 0.6, 0], up: [0, 1, 0] });
  scene.createMesh({ name: 'Floor', mesh: Mesh.box(8, 0.2, 8), y: -0.1, color: [0.25, 0.28, 0.32] });
  scene.createMesh({ name: 'Box', mesh: Mesh.box(1, 1, 1), y: 0.5, color: [0.8, 0.3, 0.2] });
  perf.settle();

  // The last render, as it is (a captureFrame would draw another).
  const drawn = () => Uint8Array.from(scene.toImageData().data);
  const apart = (a, b) => { let sum = 0; for (let i = 0; i < a.length; i++) sum += Math.abs(a[i] - b[i]); return sum / a.length; };
  const was = drawn();
  const critics = {
    diagnose: () => bro.eye.diagnose(scene),
    lookdev: () => bro.eye.lookdev(scene, {}),
    'lookdev of one node': () => bro.eye.lookdev(scene, { target: 'Box', isolate: true }),
    sweep: () => bro.eye.sweep(scene, { states: [{ label: 'as it is', apply() {} }] }),
  };
  for (const [name, run] of Object.entries(critics)) {
    run();
    const d = apart(was, drawn());
    assert(d < 1, `after ${name} the scene is drawn as it was (${d.toFixed(2)}/255 apart)`);
  }
  console.log('PASS the critics leave the scene drawn as it is');
})();
