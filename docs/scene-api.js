// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * =============================================================================
 * bro Scene Graph API Reference
 * =============================================================================
 *
 * 3D Scene Graph containing hierarchically nested nodes (MeshNode, SkinnedMeshNode,
 * InstancedMeshNode, LightNode, CameraNode, ParticleNode, HtmlNode, ShapeNode, SpriteNode).
 *
 * This file is the graph itself: `SceneGraph` (factories, cameras, render
 * settings, raycasts, capture, moving a scene between canvases) and the
 * `SceneNode` core every node shares (identity, hierarchy, transforms,
 * camera projection). The per-type half - the create* option dictionaries
 * and the SceneNode members for meshes, shaders, LOD,
 * instances, splats, audio emitters and skeletal playback - is
 * docs/scene-nodes-api.js. Lighting configs are docs/lighting-api.js.
 *
 * @typedef {Object} SceneNodeOptions
 * @property {string} [name]
 * @property {Array<number>} [position]
 * @property {Array<number>|Float64Array} [origin] - Optional f64 world-space anchor `[x, y, z]`; automatically rebased against `scene.cameraOrigin` every frame without invalidating cached shadow pages.
 * @property {Array<number>} [rotation]
 * @property {Array<number>} [scale]
 * @property {boolean} [visible]
 */

/**
 * Camera view for setCamera() (the imperative view) and createCamera() (a
 * camera node). Three shapes:
 *
 *   perspective (default): { fov=60, near=0.1, far=1000, aspect, eye, target, up }
 *   quaternion:            { fov, near, far, aspect, eye, quaternion: [x,y,z,w] }
 *     camera local -Z is forward; `quaternion` overrides target/up/mode
 *   orthographic:          { mode: "orthographic", size=10, near, far, aspect, eye, target, up }
 *
 * `position` is accepted as an alias of `eye` and `lookAt` of `target`.
 * @typedef {Object} SceneCameraOptions
 * @property {number} [fov] -  Vertical field of view in degrees (perspective only, default 60).
 * @property {number} [near] -  Near clipping plane (default 0.1).
 * @property {number} [far] -  Far clipping plane (default 1000).
 * @property {Array<number>} [eye] -  Camera position [x,y,z] (default [0,5,-10]). `position` is an alias.
 * @property {Array<number>} [target] -  Look-at point [x,y,z] (default [0,0,0]). `lookAt` is an alias.
 * @property {Array<number>} [up] -  Up vector [x,y,z] (default [0,1,0]).
 * @property {number} [aspect] - width/height. Omit it (or pass <= 0) and the projection is built from
the current canvas size AND flagged to auto-follow future canvas
resizes, which is normally what you want; an explicit aspect pins the
projection. With no canvas size yet the omitted case falls back to 4/3.
 * @property {Array<number>} [quaternion] - [x,y,z,w] camera orientation, local -Z forward. Set, it overrides
target/up/mode: the 6DOF / FPS path that avoids target+up precision loss.
 * @property {string} [mode] -  "perspective" (default) or "orthographic" / "ortho".
 * @property {number} [size] -  Orthographic view height in world units (default 10).
 * @property {Array<number>} [origin] - setCamera only: where the scene's origin lies in a larger world,
[x,y,z] in f64 (kept until given again; default [0,0,0]). A world kept about the camera for precision
(a planet moved under a camera held at [0,0,0]) passes its camera's true position each frame, so what
the renderer carries over frames follows the camera's real motion: the volumes' history reprojects by
the eye's motion plus the origin's. Without it a world moved under a still camera smears its volumes
along the motion.
 */

/**
 * @typedef {Object} WindConfig
 * @property {Array<number>} [direction] -  Sway direction [x,y,z] (default [1,0,0]).
 * @property {number} [strength] -  Displacement amplitude in world units (default 0: no sway).
 * @property {number} [frequency] -  Oscillation frequency in rad/s (default 1.5).
 *
 * The wind field (what vegetation bends with; see vegetation-api.js
 * "Vegetation records"). It blows along `direction`. Every field is optional and a
 * field left out keeps its value; strength / frequency above do not touch it.
 * @property {number} [speed] -  Steady wind in m/s (default 2.5, a breeze; 0 with gust 0 is a calm). It breathes ±28 % over a few minutes.
 * @property {number} [gust] -  Gust amount: 0 none, 1 a gusty day (default), 2 a gale's.
 * @property {number} [gustSpeed] -  How fast the gust bands travel downwind, m/s (default 9).
 * @property {number} [gustScale] -  A gust band's length along the wind in m (default 45; 1.85× that across it).
 * @property {number} [drift] -  Radians the direction wanders either side of `direction`, slowly (default 0.5).
 */

/**
 * @typedef {Object} WindSample
 * @property {Array<number>} velocity -  The wind [x, 0, z] in m/s at the point now: the steady speed plus 4 m/s per unit of gust, along the drifting direction with a little cross-wind wobble.
 * @property {number} gust -  The gust band over the point now (0 between bands, up to ~1.7 × the gust amount inside one).
 * @property {number} speed -  |velocity|.
 */

/**
 * Shared geometry (`createGeometry`), frozen.
 * @typedef {Object} SceneGeometry
 * @property {number} id - The scene's handle for it (from 1, never reused).
 * @property {function(): void} release - Give up the scene's hold (its nodes keep theirs).
 */

/**
 * @typedef {Object} SceneRaycastResult
 * @property {boolean} [hit]
 * @property {SceneNode} [node]
 * @property {number} [instance]
 * @property {Array<number>} [point]
 * @property {Array<number>} [normal]
 * @property {number} [distance]
 */

/**
 * The last frame's counters (`cullStats()`), and the world service's state.
 * The world service (scene/world/world_service.h) makes what does
 * not depend on the view (shadow pages, the atmosphere's tables) in the time
 * the frame leaves under its target (`setFrameTarget`), most wrong on screen
 * first.
 * @typedef {Object} SceneCullStats
 * @property {number} [totalNodes]
 * @property {number} [renderedNodes]
 * @property {number} [culledNodes]
 * @property {number} [pipelineSkips] draws the frame skipped because their pipeline was still building
 *   (a window's policy, `perf.asyncShaders(true)`); a draw whose variant is building but whose sibling
 *   across a cut (a near clip, an alpha cutoff, a fade) is built draws with that one and is not skipped
 * @property {number} [gpuMs] the GPU time (ms, its timestamps) of the newest of this scene's renders
 *   the GPU has finished, a frame or two behind the one drawn; read without waiting, in a window as
 *   in headless (-1 before any)
 * @property {number} [shadowDrawn]   shadow casters drawn this frame (per caster × page view)
 * @property {number} [shadowCulled]  shadow casters culled
 * @property {number} [rtTriArena]  the ray world's triangle arena, its high-water mark (triangles;
 *   8,388,608 at most, fewer where one storage buffer holds less): a mesh's range is given back
 *   once the frames that read it retire, and reused, so it follows the most the ray world has held
 *   at once, not all it ever held. A mesh that finds no room is left out of what rays meet and casts
 *   no ray-traced shadow; the log says so once
 * @property {number} [rtTriLive]   of those, the triangles the live BLASes hold
 * @property {number} [rtInstances] things the rays can meet: one for each mesh, and for each instance of an instanced one
 * @property {number} [rtLeftOut]   those there was no room for (16384 at most): neither bounce light nor reflections know them
 * @property {number} [shadowPagesNeeded]    shadow pages the newest marking of the depth buffer named
 * @property {number} [shadowPagesResident]  of those, the pages drawn and sampled this frame
 * @property {number} [shadowPagesDrawn]     pages drawn into the cache this frame (0 in a still scene;
 *   a spot or point light's pages a moving caster touches are redrawn each frame it moves)
 * @property {number} [shadowPagesWanted]    needed pages left for a later frame; a coarser (or finer)
 *   resident level shows in their place meanwhile
 * @property {number} [shadowPagesEvicted]   pages taken from others this frame (least recently used)
 * @property {number} [shadowPagesBuilding]  while the sun's next clipmap is built (after a turn past
 *   about 0.1 degree), its needed pages not drawn yet (coarser ones than asked for while the sun
 *   turns fast); it is shown when this reaches 0
 * @property {number} [shadowViews]          the views (page rects) the shadow pass drew into the cache
 * @property {number} [shadowLightsLeftOut] lights with `castsShadow` that cast none this frame: the maps hold
 *   the sun and 48 more, a spot light one and a point light six (eight point lights)
 * @property {number} [shadowFootprintBias] levels coarser than a texel a pixel the sun's shadow is taken
 *   because the view needs more pages than the pool holds (0 normally; it steps back once the view needs few)
 * @property {Array<string>} [shadowMoving]  the names of the casters drawn this frame as moving: into
 *   the sun's moving cascades (drawn every frame about the eye), out of its cached depth
 * @property {Array<string>} [shadowRedrawn] the names of the casters whose change this frame made the
 *   pages they touch stale (one that began to move, came to rest, was edited, or went; '' for a node
 *   no longer in the scene): what to look at when `shadowPagesDrawn` jumps in a still view
 * @property {number} [worldBudgetMs]   the world service's budget this frame: GPU ms the last frames left
 *   under the target (their heaviest of the last four, less the service's own share), never under a
 *   floor of 0.1 ms, and the floor after a frame over the target
 * @property {number} [worldSpentMs]    the jobs granted this frame, at each kind's cost measured from GPU
 *   timestamps
 * @property {number} [worldJobs]       jobs granted this frame
 * @property {number} [worldQueued]     jobs left for a later frame
 * @property {number} [worldWorstError] the largest error left queued, in pixels on screen (what is shown
 *   in its place); 0 when nothing waits
 * @property {Object<string, number>} [worldKindMs] each kind of job's GPU ms a unit by its name, as last
 *   measured (its guess until it is): `shadow pages`, ...
 * @property {number} [exposureEv]      the exposure applied (EV100, `setExposure`), read back from the GPU a
 *   few frames late
 * @property {number} [meteredEv]       auto exposure: the EV100 that frame's histogram metered (fixed: the setting)
 * @property {number} [exposureScale]   the multiplier the HDR frame got before the tone curve
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * The members every node has. Node-type members (meshes, shaders, LOD,
 * instances, splats, audio emitters, skeletal playback, billboards) continue
 * this class in docs/scene-nodes-api.js, the vegetation records' in
 * docs/vegetation-api.js.
 */
class SceneNode {

  /**
   * @readonly
   * @type {number}
   */
  id;

  /**
   * @type {string}
   */
  name;

  /**
   * @type {boolean}
   */
  visible;

  /**
   * @type {number}
   */
  x;

  /**
   * @type {number}
   */
  y;

  /**
   * @type {number}
   */
  z;

  /**
   * @type {Array<number>}
   */
  position;

  /**
   * Getter returns `number` (`rotationZ` in radians); setter accepts `number` (sets `rotationZ`) or `Array<number>` (`[rx, ry, rz]` Euler radians or `[qx, qy, qz, qw]` quaternion).
   * @type {number|Array<number>}
   */
  rotation;

  /**
   * @type {number}
   */
  rotationX;

  /**
   * @type {number}
   */
  rotationY;

  /**
   * @type {number}
   */
  rotationZ;

  /**
   * @type {Array<number>}
   */
  scale;

  /**
   * @type {number}
   */
  scaleX;

  /**
   * @type {number}
   */
  scaleY;

  /**
   * @type {number}
   */
  scaleZ;

  /**
   * @type {Array<number>}
   */
  quaternion;

  /**
   * @type {number}
   */
  fov;

  /**
   * @type {number}
   */
  near;

  /**
   * @type {number}
   */
  far;

  /**
   * @type {number}
   */
  aspect;

  /**
   * @type {number}
   */
  orthoHeight;

  /**
   * @type {string}
   */
  projection;

  /**
   * @readonly
   * @type {Array<number>}
   */
  worldPosition;

  /**
   * @readonly
   * @type {Array<number>}
   */
  worldMatrix;

  /**
   * @readonly
   * @type {SceneNode|null}
   */
  parent;

  /**
   * @readonly
   * @type {Array<SceneNode>}
   */
  children;

  /**
   * @param {SceneNode} child
   * @returns {SceneNode}
   */
  add(child) {}

  /**
   * @param {SceneNode} child
   */
  remove(child) {}

  /**
   * @param {SceneNode} child
   * @returns {SceneNode}
   */
  addChild(child) {}

  /**
   * @param {SceneNode} child
   */
  removeChild(child) {}

  destroy() {}

  /**
   * @param {number} x
   * @param {number} y
   * @param {number} z
   * @returns {SceneNode}
   */
  setPosition(x, y, z) {}

  /**
   * Three numbers are turns about x, y and z in DEGREES; four are a quaternion.
   * @param {number} x
   * @param {number} y
   * @param {number} z
   * @param {number} [w]
   * @returns {SceneNode}
   */
  setRotation(x, y, z, w) {}

  /**
   * @param {number} x
   * @param {number} [y]
   * @param {number} [z]
   * @returns {SceneNode}
   */
  setScale(x, y, z) {}

  /**
   * @param {Array<number>} target
   * @param {Array<number>} [up]
   * @returns {SceneNode}
   */
  lookAt(target, up) {}

  /**
   * @param {number} x
   * @param {number} y
   * @param {number} [z]
   * @returns {Object}
   */
  localToWorld(x, y, z) {}

  /**
   * @param {number} x
   * @param {number} y
   * @param {number} [z]
   * @returns {Object}
   */
  worldToLocal(x, y, z) {}

}

/**
 * A scene canvas clears to transparent: where nothing draws (and no sky or
 * environment background is set), the canvas element's CSS background and
 * the page behind it show through. For a solid backdrop, style the canvas
 * (`canvas.style.background = '#1a1a1a'`) or set an environment.
 */
class SceneGraph {

  /**
   * @readonly
   * @type {SceneNode}
   */
  root;

  // ── Moving a scene to another canvas ──────────────────────────────────────
  //
  // A scene belongs to the canvas that created it, and by default dies with
  // it: when that canvas leaves the DOM the engine reclaims the graph and
  // everything it uploaded. To rebuild a page around a live world (swap the
  // canvas element, re-render a panel) without re-authoring and re-uploading
  // it, move the scene instead:
  //
  //     scene.keepAlive = true;          // survive the old canvas leaving the DOM
  //     oldCanvas.remove();              // ... the page rebuilds ...
  //     scene.attachTo(newCanvas);       // same nodes, same GPU buffers/textures
  //
  // or, with both canvases live, just `scene.attachTo(newCanvas)`. Meshes,
  // textures, instance buffers, materials, lights, camera and animation state
  // all stay; nothing is re-uploaded (tests/scene/test_scene_attach.js checks
  // the upload counters). Only the canvas binding changes: the new canvas
  // composites the scene from its next frame, its size drives the aspect as
  // usual, and `newCanvas.getContext('scene')` answers this scene.

  /**
   * Show this scene on `canvas` (a <canvas> of the page, or of a frame or a
   * window of it, with no other context, or none yet). A scene goes with the
   * document it was made in, wherever it is shown. The canvas it was on stops showing it and
   * may take a new scene of its own. Returns the scene. TypeError for a
   * non-canvas, a canvas with a 2d/webgl context, or one already showing
   * another scene.
   *
   * @param {HTMLCanvasElement} canvas
   * @returns {SceneGraph}
   */
  attachTo(canvas) {}

  /**
   * Park the scene on no canvas: it is not rendered (and costs no GPU time)
   * until attachTo, and it is not reclaimed with a canvas. A parked scene
   * lives until it is attached again or the page unloads - drop the last
   * reference to one and its GPU memory stays held until then.
   *
   * @returns {SceneGraph}
   */
  detach() {}

  /**
   * Whether the scene is on a canvas (false while parked).
   * @readonly
   * @type {boolean}
   */
  attached;

  /**
   * When true, the scene is parked (see detach) instead of destroyed when
   * its canvas leaves the DOM or is collected, ready for attachTo. Default
   * false: the scene is reclaimed with its canvas.
   * @type {boolean}
   */
  keepAlive;

  /**
   * @type {number}
   */
  cameraX;

  /**
   * @type {number}
   */
  cameraY;

  /**
   * @type {number}
   */
  cameraZoom;

  /**
   * @type {boolean}
   */
  showLightIcons;

  /**
   * @type {boolean}
   */
  frustumCulling;

  /**
   * The multiplier the last frame got before the tone curve, as
   * `cullStats().exposureScale`: to be read every frame, where `cullStats()`
   * makes lists of names each time.
   * @type {number}
   * @readonly
   */
  exposureScale;

  /**
   * The exposure applied (EV100), as `cullStats().exposureEv`, for reading every frame.
   * @type {number}
   * @readonly
   */
  exposureEv;

  /**
   * @type {number}
   */
  renderScale;

  /**
   * @type {number}
   */
  msaa;

  /**
   * Read-only: the sample count frames draw with, `msaa` clamped to the
   * highest count the GPU supports at or below it (Lavapipe and Apple GPUs
   * stop at 4; Lavapipe has no 2). 1 with MSAA off, on `--no-gpu`, or before
   * the GPU is up.
   * @readonly
   * @type {number}
   */
  msaaSamples;

  /**
   * Read-only: hardware ray queries (VK_KHR_ray_query) serve this scene's
   * ray-traced GI, reflections, shadows and `raycastBatch`/`raycastTensor`.
   * False on a device without them (MoltenVK), with `BRO_RAY_QUERY=0`,
   * `--no-gpu`, or before the first render.
   * @type {boolean}
   */
  rayQuery;

  /**
   * @type {SceneNode|null}
   */
  activeCamera;

  /**
   * @readonly
   * @type {Array<number>}
   */
  viewMatrix;

  /**
   * @readonly
   * @type {Array<number>}
   */
  projectionMatrix;

  /**
   * @readonly
   * @type {Array<number>}
   */
  cameraEye;

  /**
   * @param {SceneNodeOptions} [opts]
   * @returns {SceneNode}
   */
  createNode(opts) {}

  /**
   * @param {ShapeNodeOptions} [opts]
   * @returns {SceneNode}
   */
  createShape(opts) {}

  /**
   * @param {SpriteNodeOptions} [opts]
   * @returns {SceneNode}
   */
  createSprite(opts) {}

  /**
   * @param {MeshNodeOptions} [opts]
   * @returns {SceneNode}
   */
  createMesh(opts) {}

  /**
   * Geometry many mesh nodes draw: a snapshot of `mesh` (later changes to
   * the Mesh do not reach it), its tangents, bounds, vegetation records'
   * height and raycast BVH made once, and one GPU copy for every node made
   * with `createMesh({ geometry })`. Such a node costs its transform and
   * material alone: a stand of one plant's copies, or a level of detail
   * swapped for the next as the camera moves, uploads nothing. `release()`
   * gives up the scene's hold; the nodes drawing it keep it (and its GPU
   * copy) until they are gone, and no new node can be made from it.
   *
   * @example
   *   const near = scene.createGeometry(leavesL3), far = scene.createGeometry(leavesL24);
   *   let node = scene.createMesh({ geometry: near, position: [x, 0, z] });
   *   // later, as the camera moves away: no upload
   *   node.destroy();
   *   node = scene.createMesh({ geometry: far, position: [x, 0, z] });
   *
   * With `{ skin }` (four weights and joints a vertex, at most 256 bones)
   * the geometry is skinned, for `createSkinnedMesh` and `createCreature`
   * (`geometry`, and `lods` of it): its skin has one GPU copy too.
   * @example
   *   const lods = [[body, 14], [coarser, 45], [coarsest, Infinity]]
   *       .map(([{ mesh, skin }, maxDist]) => ({ geometry: scene.createGeometry(mesh, { skin }), maxDist }));
   *   for (const at of spots) scene.createCreature({ lods, ...rig, at });
   * @param {Mesh} mesh
   * @param {{skin?: SkinData}} [opts]
   * @returns {SceneGeometry}
   */
  createGeometry(mesh, opts) {}

  /**
   * @param {SkinnedMeshNodeOptions} [opts]
   * @returns {SceneNode}
   */
  createSkinnedMesh(opts) {}

  /**
   * @param {InstancedMeshNodeOptions} [opts]
   * @returns {SceneNode}
   */
  createInstancedMesh(opts) {}

  /**
   * @param {GaussianSplatNodeOptions} [opts]
   * @returns {SceneNode}
   */
  createGaussianSplat(opts) {}

  /**
   * @param {HtmlNodeOptions} [opts]
   * @returns {SceneNode}
   */
  createHtmlNode(opts) {}

  /**
   * CSS every HtmlNode of this scene takes, as its own adopted sheet (the
   * page's UI classes, for HUD elements over the scene). Parsed once; a node
   * made later takes it too. Empty or null clears it.
   * @param {string|null} css
   */
  setHtmlStyle(css) {}

  /**
   * @param {LightNodeOptions} [opts]
   * @returns {SceneNode}
   */
  createLight(opts) {}

  /**
   * @param {ParticleNodeOptions} [opts]
   * @returns {SceneNode}
   */
  createParticles(opts) {}

  /**
   * @param {Particles3DNodeOptions} [opts]
   * @returns {SceneNode}
   */
  createParticles3D(opts) {}

  /**
   * @param {DecalNodeOptions} [opts]
   * @returns {SceneNode}
   */
  createDecal(opts) {}

  /**
   * A medium over the whole view: clouds, fog banks, smoke, light shafts.
   * Not a surface: each frame it runs one triangle over the view whose
   * brokernel module (`module`, its source; `file` names it in errors;
   * `modules` gives `{ name: source }` app modules to import; `uniforms`
   * gives initial uniform values by field name) is registered as `hook`
   * beside the engine's modules (`src/scene/vulkan/shaders/common/*.bk`,
   * `draw/volume.bk`) and compiled by brass (`scene`, `atmosphere`,
   * `lighting`, `sun_shaft`, `custom`, `volume`, `near` and `hook` are the engine's
   * module names and refused in `modules`). It defines:
   *
   *   pub fn volume(ray: volume::Ray) -> volume::Light
   *   pub fn medium_range() -> f32          (optional, with medium, for the near grid)
   *   pub fn medium(pos: vec3<f32>, dir: vec3<f32>, footprint: f32) -> volume::Medium
   *
   * and marches the pixel's ray: `ray.dir` unit and camera-relative (the eye
   * at the origin; `scene::camera.eye_world` is its absolute position), up to
   * `ray.scene_dist`, the opaque surface's distance along the ray (1e30 over
   * the sky), starting from `ray.near` (0 without a near grid), with
   * `ray.pixel` the centre of the pixel it is marched in (to offset steps by).
   * `volume::light(radiance, transmittance, depth)` builds the `volume::Light`
   * return value: `radiance`, the light the medium sends the eye (as it leaves
   * the medium), `transmittance` (from 1), the share of what lies behind that
   * comes through, and `depth`, the distance its light comes from. The pixel
   * becomes scene * transmittance + airT * radiance + (1 - transmittance) * airL,
   * airT and airL the air between the eye and `depth` (aerial perspective,
   * else fog), whose own light the scene behind already carries. The module
   * may call `lighting::to_sun()` (unit, to the sun), `volume::sun_light(pos)`
   * (the sun's illuminance at camera-relative pos, through the air and the
   * clouds, but for shadow), `sun_shaft::at(pos, width)` (the share of it that
   * what stands still lets by, from the shadow pages with texels of about
   * `width` m, one tap; a surface's hook may ask it too),
   * `volume::sky_light(pos, n)` (the sky's irradiance over pi on a surface
   * facing n) and `volume::footprint(t)` (the width, m, of what the ray's
   * light stands for at distance t along it, which a medium resolves itself
   * to: a pixel's cone for the pixel's ray, its width on an orthographic
   * camera). A render marches a quarter of the pixels, one of each 2 x 2
   * block, the four in turn, so every pixel is marched every fourth render
   * at its own ray (`ray.pixel` is that pixel's centre). The volumes draw, in
   * tree order, into a target of their own (each over the ones before it),
   * which is reconstructed over renders at the frame's full size before it
   * lands on the scene, after the opaque surfaces, their sky and the decals,
   * before SSR and translucent surfaces: last render's result is found again
   * where `depth` reprojects the pixel to (the sky's direction where nothing
   * set it), kept within the range of this render's marches about the pixel,
   * and a pixel marched this render blends its march in at 10% once it holds
   * a few (more while it holds fewer). So a march may offset its steps per
   * pixel and per march (`volume::march_index()`, which changes once each
   * pixel has been marched) and its grain averages out, where a fixed offset
   * is a fixed grain. A pixel no history covers (the first render, a resize,
   * another set of volumes, what came into view) takes the marches about it
   * until its own comes round; a converged still holds each pixel's own ray.
   *
   * The medium near the eye may instead be given point by point, where a
   * march from inside a medium takes most of its steps in the first
   * kilometre and a dozen neighbouring pixels take the same ones. A module
   * that also defines `medium_range()` and `medium(pos, dir, footprint)` has
   * its medium integrated once a render over a grid on the view (froxels:
   * cells of 8 pixels a side, 128 slices from the eye to `medium_range()`,
   * about evenly spaced to a 64th of the range and in proportion to the
   * distance beyond; none while it returns 0), and each pixel reads the grid
   * to its opaque depth. `medium` answers at camera-relative `pos` on the ray
   * along unit `dir`, at the cell's `footprint`, as four parts of the cell's
   * rays (`scatter0..3` and `extinction`), each with its own scatter (light
   * sent toward the eye a metre) and extinction (a component, 1/m), the cell's
   * light their mean: what the cell does not resolve is cover, a part holding
   * all of the medium or none, so a cloud over a third of a cell passes two
   * thirds of what lies behind it (a resolved medium gives the four alike).
   * `clear` is how far on along `dir` the medium is provably absent (0 when it
   * cannot say), slices within it not asked. Each slice is sampled at one
   * point, moved within it every render, and integrated in closed form with
   * the light constant across it. `volume` then marches on from `ray.near`
   * (the range; 0 for the meter's rays and without a near grid) and its light
   * is seen through the near medium's.
   *
   * It casts no shadow and is never culled. The incident exposure meter
   * (setExposure) reads it: once a frame `volume` also runs from the eye along
   * four rays in a cone of 3 degrees about the sun (the share they pass dims
   * the sun the meter reads) and four cosine-weighted over the sky's
   * hemisphere (the share they pass dims the sky's light, and their light down
   * counts as an overcast sky's), so under an overcast deck the meter reads
   * the deck's light, not the sun it hides (the first 8 volumes in tree
   * order). The meter's rays stand for the light over the scene the view sees:
   * their `volume::footprint(t)` is at least the geometric mean of the view's
   * opaque distances (over a 4 x 4 grid of it; 20 km where all is sky), so a
   * medium resolved to it answers them as its cover over that ground lights
   * it, not by the one cloud on the ray.
   *
   * The module declares the node's values in set 4 (`common/custom.bk`): a
   * `uniform<Params>` at `@binding(4, 0)`, whose fields `setShaderUniform`
   * sets by name (32-bit scalars and vectors); textures at `@binding(4, 1)` to
   * `@binding(4, 8)` (`texture2d`, `texture2d_array`, `texture3d`;
   * `setShaderTexture`) read through `custom::linear`, `custom::repeat`,
   * `custom::repeat_s` or `custom::nearest`; and `buffer`/`read_buffer`s at
   * `@binding(4, 14)` to `@binding(4, 19)` (`setShaderBuffer`), an unbound one
   * of `.len() == 0`. `SCENE_DEBUG(name)` tests a debug view, and a Light's
   * `debug` (`vec4<f32>(rgb, 1.0)`) answers it, covering what is behind with
   * `rgb`; under a view it does not answer it lets all through. Errors carry
   * brokernel's diagnostics, or name a set-4 resource the set does not hold.
   * `BRO_KERNEL_SPIRV_DUMP=<dir>` writes each compiled stage's SPIR-V there
   * (`<entry>.<hash>.spv`), for `spirv-dis`.
   *
   * @param {{module: string, file?: string, modules?: Object<string, string>, uniforms?: Object<string, number|number[]>, name?: string}} opts
   * @returns {SceneNode}
   * @example
   * // Uniform haze, 1 km visibility, lit by the sun and the sky.
   * scene.createVolume({
   *   module: `
   *     module hook;
   *     import volume;
   *     struct Params { sigma: f32 }
   *     @binding(4, 0) var params: uniform<Params>;
   *     pub fn volume(ray: volume::Ray) -> volume::Light {
   *       let d: f32 = min(ray.scene_dist, 5000.0);
   *       let t: f32 = exp(-params.sigma * d);
   *       let p: vec3<f32> = ray.dir * (d * 0.5);
   *       let rad: vec3<f32> = (volume::sun_light(p) / 12.57 + volume::sky_light(p, vec3<f32>(0.0, 1.0, 0.0))) * (1.0 - t);
   *       return volume::light(rad, t, d * 0.5);
   *     }`,
   *   uniforms: { sigma: 0.003 },
   * });
   */
  createVolume(opts) {}

  /**
   * @param {ReflectionProbeNodeOptions} [opts]
   * @returns {SceneNode}
   */
  createReflectionProbe(opts) {}

  /**
   * @param {InteriorVolumeNodeOptions} [opts]
   * @returns {SceneNode}
   */
  createInteriorVolume(opts) {}

  /**
   * @returns {Tween}
   */
  createTween() {}

  /**
   * @returns {AnimationPlayer}
   */
  createAnimationPlayer() {}

  /**
   * @param {TerrainConfig} [opts]
   * @returns {Terrain}
   */
  createTerrain(opts) {}

  /**
   * @param {TileWorldConfig} [opts]
   * @returns {TileWorld}
   */
  createTileWorld(opts) {}

  /**
   * @param {number} id
   * @returns {SceneNode|null}
   */
  findById(id) {}

  /**
   * @param {string} name
   * @returns {SceneNode|null}
   */
  findByName(name) {}

  /**
   * @param {SceneNode} node
   */
  destroyNode(node) {}

  /**
   * Install the imperative view (see SceneCameraOptions). The LAST camera
   * call wins: setCamera deactivates the active camera node, and
   * setActiveCamera overrides an imperative view. `activeCamera` is null
   * while the imperative view is in effect.
   *
   * @param {SceneCameraOptions} [opts]
   */
  setCamera(opts) {}

  /**
   * Create a camera NODE and add it to the root. The node's WORLD transform
   * is the view (local -Z forward, +Y up); only projection parameters live
   * on the node. `active` activates it now, and every node's options are taken
   * too (`name`, `rotation`, `origin`, ...): a `quaternion` or `target` wins
   * over a `rotation`.
   *
   * @param {SceneCameraOptions & SceneNodeOptions & {active?: boolean}} [opts]
   * @returns {SceneNode}
   */
  createCamera(opts) {}

  /**
   * @param {SceneNode} camera
   */
  setActiveCamera(camera) {}

  /**
   * The tone curve (lighting-api.js, ToneMapConfig).
   * @param {ToneMapConfig} [opts]
   */
  setToneMap(opts) {}

  /**
   * Exposure in EV: fixed (the default, a scale of 1) or metered from the
   * frame on the GPU with eye adaptation (lighting-api.js, ExposureConfig,
   * which also lists physical light values).
   *
   * @example
   *   scene.setExposure({ compensation: 0.5 });           // half a stop brighter, fixed
   *   scene.setExposure({ mode: 'auto' });                // metered, adapting
   *   scene.setExposure({ mode: 'fixed', ev: 15 });       // a sunny-16 still
   * @param {ExposureConfig} [opts]
   */
  setExposure(opts) {}

  /**
   * @param {AmbientConfig} [opts]
   */
  setAmbient(opts) {}

  /**
   * Global wind sway for meshes created with `wind` set:
   * pos += direction * sin(time*frequency + dot(pos.xz, k)) * strength * bend.
   * The engine advances the wind clock from the per-frame virtual delta so
   * offline captures stay deterministic.
   *
   * The same call sets the wind field plants carrying vegetation records
   * sway in (`speed`, `gust`, `gustSpeed`, `gustScale`, `drift`): a steady
   * wind whose direction drifts slowly, with gusts that travel downwind as
   * bands, so a gust visibly crosses a grove tree by tree. Until set it is a
   * light breeze (2.5 m/s, gusty) along +x; `setWind({speed: 0, gust: 0})`
   * stills it.
   *
   * @example
   *   scene.setWind({ direction: [1, 0, 0.4], speed: 4, gust: 1.5 });   // a gusty afternoon
   *   scene.setWind({ speed: 0, gust: 0 });                             // dead calm
   * @param {WindConfig} [opts]
   */
  setWind(opts) {}

  /**
   * How wet everything lit in the scene is, 0 (dry, the default) to 1 (rained
   * on): every mesh, hook and voxel surface as it is lit, whatever made it.
   * What is porous (rough, not metal) soaks, its colour darker and deeper,
   * and a film lies over what faces the sky, its gloss with it; what is
   * polished or hooked wet already hardly changes, and what a surface's
   * `sky_visibility` keeps the sky from stays dry. A hook reads the amount as
   * `scene::wetness()`.
   *
   * @example
   *   scene.setWetness(0.8);   // after a shower
   * @param {number} amount
   */
  setWetness(amount) {}

  /**
   * The scene as a drawing: every lit surface is in the light or out of it,
   * with an edge between and a warm halftone just inside it, its shade nearly
   * one tone, warmer on skin, without gloss (a metal keeps some); light runs
   * along the upper edge of a form, and, on a mesh with `brushed: false` seen against
   * the sun, the sun's own along the edge on its side; a line runs where one thing stands before
   * another or, between two calm surfaces, where they meet sharply. The sky, the shadows, exposure, fog and the materials'
   * colours stay the scene's own. An unlit mesh is as it was but for the
   * brush. Null, or nothing, turns it off.
   *
   * @example
   *   scene.setDrawn({});                                   // light, shade and lines
   *   scene.setDrawn({ lines: 0, brush: 2, rich: 1.1 });    // painted, without lines
   * @param {{
   *   edge?: number,        // how wide the edge of the light is, 0.002 up (0.03)
   *   flat?: number,        // how little the shade turns with a surface, 0..1 (0.3)
   *   shade?: number[],     // what the shade is tinted by ([1.16, 1.28, 1.62])
   *   skin?: number[],      // what it is tinted by on skin ([1.95, 1.42, 1.4])
   *   rim?: number,         // how strong the light along an edge is, 0 none (0.55)
   *   rich?: number,        // how much fuller colours are, 1 as they are (1.22)
   *   lines?: number,       // how strong lines are, 0..1, 0 none (1)
   *   line?: number[],      // what a line leaves of the colour under it ([0.2, 0.15, 0.17])
   *   lineReach?: number,   // how far from the eye the last line is gone (110)
   *   brush?: number        // grain is gathered into strokes this many pixels wide, 0..6 (0: not)
   * }|null} [opts]
   */
  setDrawn(opts) {}

  /**
   * Keeps the view clear from the eye to a place, for a camera that stays
   * where it is put: whatever mesh stands in a cone round the line between
   * them is seen through there, softly at the cone's edge, instead of the
   * camera moving in front of it. Set each frame as the place moves; null
   * turns it off. A dither takes the pixels away, which temporal
   * antialiasing averages to transparency. Shadows and reflections stay
   * whole, and a mesh with `clears = false` (a ground, somebody one looks
   * at) is not taken away.
   *
   * The cone is narrow at the eye. Where the eye itself comes to be inside a
   * building, name the building in `boxes`: whatever lies in it goes as a
   * whole, down to the floor. Let `gone` run up and down over some frames;
   * the building just left can so come back while the next one goes.
   *
   * @example
   *   scene.setClearView({ at: [hero.x, hero.y + 1.2, hero.z], radius: 1.6, floor: hero.y + 0.1 });
   *   ground.clears = false;
   * @param {{
   *   at: number[],      // the place, in the world
   *   radius?: number,   // how wide the cone is there, m (1.5)
   *   floor?: number,    // nothing below this height is taken away (none)
   *   left?: number,     // how much of what is in the way is still seen, 0..1 (0.1)
   *   boxes?: {          // what is taken away as a whole, up to 4 of them
   *     at: number[],    // its middle, in the world
   *     half: number[],  // half its size along x, y and z, before it is turned
   *     yaw?: number,    // how it is turned, as a node's rotationY (0)
   *     gone?: number    // how much of it goes, 0..1 (1)
   *   }[]
   * }|null} [opts]
   */
  setClearView(opts) {}

  /**
   * How deep snow lies on everything lit in the scene, as wetness is: 0
   * (none, the default) to 1 (thick on it all), at y 0, and `rise` more for
   * each unit up, so that a cover below 0 with a rise is a snowline. It comes
   * down in patches on what is level first, then lies on all that faces up
   * and has the sky over it (the surface's `sky_visibility`), over the
   * surface's own relief: pale, matt and soft, its crystals glinting by the
   * eye. It has no thickness of its own. A hook reads how deep it is at a
   * height as `scene::snow(y)`, to bury what lies under it or raise the
   * ground, and says by `s.snow` (1) how much of it lies on its surface.
   *
   * @example
   *   scene.setSnow(1);             // midwinter
   *   scene.setSnow(-0.6, 0.02);    // on the tops alone, from y 30 up
   * @param {number} cover
   * @param {number} [rise=0]
   */
  setSnow(cover, rise) {}

  /**
   * The wind field at a world point now, as the vegetation shaders evaluate
   * it (the same brokernel source, run on the CPU), so a script can make
   * particles, flags or sounds follow the gust that is bending the trees.
   * `windAt(x, y, z)`, `windAt([x, y, z])` or `windAt(x, z)`; the height is
   * ignored.
   *
   * @example
   *   const w = scene.windAt(tree.position);
   *   if (w.gust > 0.5) rustle.play();
   * @param {number|Array<number>} x
   * @param {number} [y]
   * @param {number} [z]
   * @returns {WindSample}
   */
  windAt(x, y, z) {}

  /**
   * Everything setWind has set, plus the field now: `{direction, strength,
   * frequency, speed, gust, gustSpeed, gustScale, drift, time, now:
   * {direction, speed}}`. `now.direction` is the drifted direction and
   * `now.speed` the breathing steady speed at the wind clock's `time`.
   * @returns {Object}
   */
  wind() {}

  /**
   * What the scene still prepares for its view, as of its newest render: one
   * line each (auto exposure still adapting, pipelines still being built off
   * the frame thread, a new scene's first four frames, whose shadows are not
   * asked for yet, ...). [] once what the view shows is ready. The heavy first-time work runs off the frame, so a
   * page shows its own progress from this and holds back views (or warms
   * them) until it empties; headless's perf.settle waits on the same list.
   *
   * @example
   *   const status = document.querySelector('#status');
   *   const show = () => { const p = scene.pendingWork(); status.textContent = p[0] ?? ''; };
   *   scene.addEventListener('ready', () => { status.hidden = true; });
   * @returns {string[]}
   */
  pendingWork() {}

  /**
   * What the page still produces for the scene, so pendingWork() (and
   * perf.settle) waits for it too: `count` items of `kind` (a field the page
   * streams over frames: chunks queued, tiles wanted). While count is over 0
   * pendingWork() has a line `"kind: count"`; 0 clears it. Set it each frame
   * the count changes.
   *
   * @example
   *   scene.setPendingWork('cloud light', queue.length);
   * @param {string} kind
   * @param {number} count
   */
  setPendingWork(kind, count) {}

  /**
   * Show a debug view: what the scene's custom shader modules answering
   * `SCENE_DEBUG(name)` put out in `out.debug = vec4<f32>(rgb, 1.0)` (a mesh's
   * fragment hook, setShader; a volume's, createVolume), each colour as is,
   * unlit and with no air, at an exposure of 1 through a linear tone map (the
   * display's encoding applied), with no sky, bloom, colour grading or SSR.
   * A surface that does not answer is a dim grey lit from the eye (0.06 to
   * 0.26), for where things are; a volume that does not answer lets all
   * through. Any name a module tests is a view; one no module tests shows
   * all grey. The views are the debugging lens on a world's own data (the
   * share of a cell under water, a tile's level, a march's step count),
   * shown without editing its shaders. null (or '') shows none.
   *
   * The engine's own views show a mesh surface's fields as its hook left
   * them: `albedo`, `normals` (world space, 0.5 + 0.5 n), `roughness`,
   * `metallic`, `sky_visibility`, `leaf`, and `view_depth` (along the
   * camera's forward, 0 at its near plane to 1 at its far). Three show the
   * sun's shadow as the lit surface looks it up: `shadow` (its visibility,
   * 0 on a face turned from the sun), `shadow_level` (the clipmap level
   * read, a hue each, dim where it is the level the pixel's footprint wants
   * and bright where that level's page was not in and another was read;
   * black with no lookup) and `shadow_moving` (the moving cascades' share:
   * green their visibility, red where the surface is lit and no cascade
   * holds it, so nothing moving shades it; blue the more the cascade read is
   * coarser than the cached level), and `shadow_texel` the screen pixels a
   * texel of the level read covers on the surface (dark green at one or
   * under; then green, yellow at 2, red at 4, magenta at 8 and over: where
   * an edge steps and crawls as the eye moves).
   * @param {string|null} name
   * @example
   *   scene.setDebugView('water');  // a module: if (SCENE_DEBUG(water)) { out.debug = vec4<f32>(vec3<f32>(share), 1.0); }
   *   perf.settle(); screenshot('water.png');
   *   scene.setDebugView(null);
   */
  setDebugView(name) {}

  /**
   * The debug view shown and every view a shader module has named so far.
   * @returns {{shown: string|null, views: string[]}}
   */
  debugViews() {}

  /**
   * Reload custom shader modules across all nodes in the scene (re-reading
   * `.bk` files from disk when `file` names a path on disk, and re-resolving
   * modules registered via `bro.kernel.registerModule` / `bro.kernel.resolve`).
   * `sources` (`{ name: source }`) replaces a hook's own source where its
   * `file` is a name, and a module given to it in `modules` of that name
   * (bro.kernel.reload in kernel-api.js does the same for compiled modules).
   *
   * @param {Object<string, string>} [sources]
   * @returns {SceneGraph}
   */
  reloadShaders(sources) {}

  /**
   * Render a probing frame for pixel `(x, y)` with `probe("name", expr)` enabled
   * across custom mesh and volume shaders, returning the probed values written at
   * `(x, y)` (top-level keys by probe name, plus `byNode` keyed by node name).
   *
   * @param {number} x
   * @param {number} y
   * @returns {Object}
   */
  probe(x, y) {}

  /**
   * Where the GPU's time goes in custom mesh shaders: renders `frames` frames
   * with every custom mesh's fragment stage built timed by source function
   * (brokernel's CompileOptions::profile: the subgroup clock read around each
   * inlined call, VK_KHR_shader_clock), and returns each node's breakdown,
   * dearest node first. Empty when the device has no subgroup clock.
   *
   * The unit is lane-cycles: a subgroup's clock while it runs a function,
   * summed over the lanes that ran it. The clock runs while the subgroup is
   * resident, waiting on memory or on other subgroups too, so the cycles are
   * shares, not instruction counts; compare nodes and functions by them.
   * The timing itself costs a few instructions a call, which a small function
   * called often (a hash in noise) shows in its caller's self. Shaders compile
   * again for the profiling frames (cached as their own variant).
   *
   * @example
   *   const nodes = scene.profileShaders({ frames: 4 });
   *   const ground = nodes.find((n) => n.name === 'ground');
   *   for (const f of ground.functions.slice(0, 8))
   *     console.log(f.name, (100 * f.selfShare).toFixed(1) + '%', f.visits / ground.invocations);
   *
   * @param {{frames?: number}} [options] frames to render and add (default 1)
   * @returns {Array<{name: string, id: number, draws: number, stage: string,
   *   cycles: number, invocations: number,
   *   functions: Array<{name: string, self: number, total: number, visits: number,
   *     selfShare: number, totalShare: number}>}>}
   *   `stage` the entry point profiled and `cycles` its whole (`invocations`
   *   its fragments); each function's `self` its own body's lane-cycles,
   *   `total` with the functions it called, `visits` its calls by a lane,
   *   shares of `cycles`; sorted by `self`.
   */
  profileShaders(options) {}

  /**
   * `'ready'`: pendingWork() emptied (read each animation frame while a
   * listener waits), `{type: 'ready', pending: []}`; fired again each time
   * new work (a new view's) comes and goes.
   * @param {'ready'} type
   * @param {function(Object)} listener
   */
  addEventListener(type, listener) {}
  removeEventListener(type, listener) {}

  /**
   * The receivers' shadow filter (see ShadowQualityConfig in
   * docs/lighting-api.js for how shadows are cached).
   *
   * @param {ShadowQualityConfig} [opts]
   */
  setShadowQuality(opts) {}

  /**
   * @param {FogConfig} [opts]
   */
  setFog(opts) {}

  /**
   * The atmosphere: the sky, the haze, the sun's and the sky's light, one
   * model from the ground to orbit (lighting-api.js, AtmosphereConfig).
   *
   * @example
   *   sun.intensity = 128000;                          // lux above the air
   *   scene.setAtmosphere({ groundAlbedo: [0.1, 0.13, 0.05] });
   *   scene.setExposure({ mode: 'auto' });
   *   scene.setAtmosphere(null);                       // off
   * @param {AtmosphereConfig} [opts]
   */
  setAtmosphere(opts) {}

  /**
   * @param {StarfieldConfig} [opts]
   */
  setStarfield(opts) {}

  /**
   * @param {TiltShiftConfig} [opts]
   */
  setTiltShift(opts) {}

  /**
   * @param {BloomConfig} [opts]
   */
  setBloom(opts) {}

  /**
   * @param {SSAOConfig} [opts]
   */
  setSSAO(opts) {}

  /**
   * The bounce light (lighting-api.js, BounceConfig); on by default.
   * `false` or no argument turns it off. Pass `frame: vesselNode` to lock
   * the voxel GI clipmap to a moving/rotating 6-DOF node's local frame.
   *
   * @example
   *   scene.setBounce({ intensity: 1.5, voxel: 0.25, frame: shipRoot });
   *   scene.setBounce(false);                          // off
   * @param {BounceConfig|false} [opts]
   */
  setBounce(opts) {}

  /**
   * The active bounce GI anchor node set via `setBounce({ frame })`, or `null`
   * when bounce GI is anchored in world space.
   * @readonly
   * @type {SceneNode|null}
   */
  bounceFrame;

  /**
   * Double-precision (`f64`) floating-origin anchor `[x, y, z]` of the scene
   * camera (also set via `setCamera({ origin })`). Shifting `cameraOrigin`
   * rebases every node with an f64 `node.origin` transparently without
   * dirtying cached sun or local shadow pages.
   * @type {Float64Array|Array<number>}
   */
  cameraOrigin;

  /**
   * @param {SSRConfig} [opts]
   */
  setSSR(opts) {}

  /**
   * @param {DepthOfFieldConfig} [opts]
   */
  setDepthOfField(opts) {}

  /**
   * Loads a colour-grading LUT strip (`path`, `size` inferred from the strip
   * when 0, `amount` 0..1) and applies it as the last tonemap stage; false
   * when the strip fails to decode (the log says why). Call with no options (or null) to clear.
   *
   * @param {ColorLUTConfig} [opts]
   * @returns {boolean}
   */
  setColorLUT(opts) {}

  /**
   * @param {boolean} enabled
   */
  setFXAA(enabled) {}

  /**
   * The light the ground throws back up: `color` is the albedo of a level
   * ground (linear rgb, e.g. a meadow's `[0.12, 0.16, 0.07]`), lit by the
   * dominant directional light and the environment's sky, and it lights
   * every surface's lower hemisphere on top of the environment. A panorama's
   * ground is rarely the scene's (a sky-only one has none), and under a high
   * sun this bounce is most of the light in the shade on anything upright:
   * a trunk under its crown, a wall, a leaf's underside. Null or `[0, 0, 0]`
   * (the default): none. Needs an environment (setEnvironment).
   *
   * @param {number[]|null} color
   */
  setGroundBounce(color) {}

  /**
   * Dither the tonemapped image as it is written at 8 bits a channel. On by
   * default: a triangular noise of one level, fixed per pixel, so slow
   * gradients (a sky, haze over far hills) do not band into plateaus one
   * level apart. Off gives the exact quantised values, for a test that reads
   * single pixels (`captureFrame`).
   *
   * @param {boolean} enabled
   */
  setDither(enabled) {}

  /**
   * The frame's GPU target in milliseconds: 2.78 by default (360 fps on an
   * RTX 4090), 16.7 for 60 fps. The world service spends what each frame
   * leaves under it on world work (shadow pages, the atmosphere's tables),
   * and only its floor while frames run over it; `cullStats()`'s `world*`
   * counters show its state. A value of 0 or less restores the default.
   *
   * @param {number} ms
   */
  setFrameTarget(ms) {}

  /**
   * @param {number} scale
   */
  setRenderScale(scale) {}

  /**
   * Multisample the scene's colour and depth. 0 or 1 is off. The frame uses
   * the highest count at or below `samples` that the GPU supports (Apple GPUs
   * stop at 4); `msaa` reads back the request and `msaaSamples` the count
   * in use.
   * @param {number} samples
   */
  setMSAA(samples) {}

  /**
   * Temporal antialiasing, and upsampling. The scene is drawn through a
   * camera moved by a part of a pixel a render, and the renders are gathered:
   * edges, thin leaves and glints settle to their average over about a dozen
   * of them, at less than a single multisampled render costs. With `scale`
   * below 1 the scene is drawn that much smaller a side and the renders fill
   * in the output's own pixels between them; overlays, gizmos and the page
   * stay at full size.
   *
   * A surface is followed by the camera's motion and by its own: a mesh
   * node's as it is moved or turned, a skinned one's by its bones, and what a
   * hook's `vertex` moves by `v.time` (a blade in the wind), and the instances
   * of an InstancedMesh with `followInstances`. It stays sharp as it goes. A
   * blended one is followed where it is most of what its pixel shows (alpha
   * 0.6 and up); where it is less, what is behind it is. What moves in any
   * other way (instances whose matrices change without that) is kept to the
   * colours about it, so it does not trail, and is a little softer while it
   * moves. 3D particles are drawn over the gathered picture, unjittered and
   * at the output's size, and are kept out of it, so a small mote moving
   * each frame keeps its full strength. It works with or without `setMSAA`,
   * and is off by default.
   *
   * A fixed exposure (`setExposure`) set half a stop or more from the last
   * render's is taken for a cut, the hour or the place jumped: no render's
   * history carries across it, this one's or the volumes' or the shadows'.
   *
   * @example
   *   scene.setTemporalAA({ scale: 0.75 });   // three quarters a side
   *   scene.setTemporalAA(false);             // off
   * @param {boolean|{enabled?: boolean, scale?: number, sharpness?: number}} opts
   *   `scale` 0.5..1 (default 1); `sharpness` 0..1 (default 0.3), how far the
   *   gathered picture is sharpened as it is shown
   */
  setTemporalAA(opts) {}

  /**
   * Image-based lighting and sky from an HDR panorama (`panorama` or `hdr`),
   * plus its `intensity` and `rotation`; null clears it. The panorama is a
   * file, decoded now, or pixels, copied now; it is baked on the next frame.
   *
   *     const pixels = new Float32Array(256 * 128 * 3);   // linear light, the zenith's row first
   *     scene.setEnvironment({ panorama: { pixels, width: 256, height: 128 } });
   *
   * @param {EnvironmentConfig} [opts]
   * @returns {boolean} false when the panorama's file does not decode or is
   *   larger than the GPU's image limit (the previous environment stays, and
   *   the log says why). Pixels it cannot use, and any other wrong argument, throw.
   */
  setEnvironment(opts) {}

  /**
   * @param {boolean} enabled
   */
  setFrustumCulling(enabled) {}

  /**
   * @returns {SceneCullStats}
   */
  cullStats() {}

  clear() {}

  /**
   * @param {Array<number>} origin
   * @param {Array<number>} direction  Of any length but zero.
   * @param {number} [maxDist]
   * @returns {SceneRaycastResult|null} null when it meets nothing
   */
  raycast(origin, direction, maxDist) {}

  /**
   * Casts `N` world-space rays in one batch against the live hardware
   * `SceneRayWorld` TLAS (including static meshes, skinned meshes, GPU
   * `setVertexBuffer` dynamic BLASes, CPU and zero-copy GPU `setInstanceRows`
   * + `setInstanceCountBuffer` instanced meshes, `.bk` vertex-displaced hooks,
   * alpha-cutout proxy textures, and carved `VoxelWorldNode` SVDAG geometry).
   * Falls back to CPU scene + SVDAG traversal when hardware ray queries are
   * unavailable (`--no-gpu`, `BRO_RAY_QUERY=0`, or before the first render).
   *
   * Writes 9 numbers per ray:
   *   `[distance (-1 if miss), px, py, pz, nx, ny, nz, nodeId (0 if miss), transmission]`
   *
   * When `out` (`Float32Array`, `Float64Array`, or `KernelBuffer` of length
   * `>= 9 * N`) is supplied, writes in place and returns the hit count. When
   * `out` is omitted or null, returns a new `Float32Array(9 * N)`.
   *
   * @param {Float32Array|Float64Array|number[]} origins     `3 * N` ray origins
   * @param {Float32Array|Float64Array|number[]} directions  `3 * N` ray directions
   * @param {number|Float32Array|Float64Array|number[]} [maxDistance=1000]
   * @param {Float32Array|Float64Array|object|null} [out]
   * @param {{mask?: number, cpu?: boolean}} [options]
   * @returns {Float32Array|number}
   */
  raycastBatch(origins, directions, maxDistance, out, options) {}

  /**
   * World-space pick ray through a canvas-local pixel. `x`/`y` are CSS
   * pixels relative to the canvas content box (top-left origin), e.g.
   * `ev.clientX - canvas.getBoundingClientRect().left`. Works for every
   * camera: `setCamera` (perspective or orthographic), `setCameraQuat`, and
   * an active camera node. Orthographic rays are parallel: `dir` is the
   * camera forward and `origin` slides across the view plane.
   *
   *     const r = canvas.getBoundingClientRect();
   *     const ray = scene.unprojectLocal(ev.clientX - r.left, ev.clientY - r.top);
   *     const hit = ray && scene.raycast(ray.origin, ray.dir, 100);
   *
   * @param {number} x
   * @param {number} y
   * @returns {?{ origin: number[], dir: number[] }} `dir` is unit length;
   *   null before the canvas has a size
   */
  unprojectLocal(x, y) {}

  /**
   * The inverse of unprojectLocal: the canvas-local CSS pixel a world point
   * renders at under the current camera. Add the canvas rect's left/top for
   * a page position (to click a 3D object from a test, or to place a DOM
   * label over it). Also takes one `[x, y, z]` array.
   *
   * @param {number} x
   * @param {number} y
   * @param {number} z
   * @returns {?{ x: number, y: number, depth: number, behind: boolean }}
   *   `depth` is the distance along the camera forward axis; `behind` is true
   *   at or behind the camera plane (x/y are then meaningless). null before
   *   the canvas has a size.
   */
  projectLocal(x, y, z) {}

  /**
   * The scene's last render, read back. A frame skips a draw whose pipeline
   * is still being built (docs/code-cache.md "Pipelines built off the frame
   * thread"); when the last one did, the scene renders again first, waiting
   * for those pipelines, so the picture holds everything.
   * @returns {ImageData}
   */
  toImageData() {}

  /**
   * Renders the scene now and reads it back, holding everything it draws
   * (it waits for a pipeline still being built, where a frame skips it, and
   * renders again where more blended surface came into view at once than a
   * frame had room for, which shows holes in it); a scene whose output it
   * samples (`asTexture`) and whose last frame skipped a draw renders again
   * first. Throws on a detached (parked) scene, which is not rendered: attach
   * it to a canvas first; and when the picture cannot be read back, the GPU
   * having failed. A film may be made of them in one loop: what each held on
   * the GPU goes as the next ones are taken.
   * @param {number} [width]
   * @param {number} [height]
   * @returns {ImageData}
   */
  captureFrame(width, height) {}

  /**
   * Copy the rendered tonemapped RGBA8 frame directly into a `KernelBuffer`
   * on the GPU (no CPU readback for LDR targets).
   * @param {KernelBuffer} buffer
   * @param {number} [width]
   * @param {number} [height]
   * @returns {{ width: number, height: number, byteLength: number }}
   */
  captureToBuffer(buffer, width, height) {}

  /**
   * Capture the rendered frame directly into a `GpuTensor` of shape
   * `[width * height, 4]` (`dtype: 'u8'` uses GPU external-memory D2D when
   * available; `dtype: 'f32'` returns normalized `[0, 1]` RGBA floats).
   * @param {{ dtype?: 'u8' | 'f32', device?: 'auto' | 'vulkan' | 'cuda' | 'metal' | 'cpu', width?: number, height?: number }} [opts]
   * @returns {{ tensor: GpuTensor, width: number, height: number, dtype: string }}
   */
  captureTensor(opts) {}

  /**
   * Bake what the scene draws into an impostor: the subject seen from a
   * `grid` x `grid` set of directions over the upper hemisphere, each view an
   * orthographic capture of the surfaces as their hooks leave them (the debug
   * views `albedo`, `normals`, `view_depth`, `aux` and `masks`), so the
   * impostor is the subject's own material rather than a second description
   * of it. Make a scene that holds only the subject (a canvas of its own),
   * attached; the bake leaves its camera on the last view and its debug view
   * off.
   *
   * A hook draws the result with the engine's `impostor` module
   * (`import impostor;`, shaders/common/impostor.bk): `impostor::views` gives
   * the three views about the direction the subject is seen from and their
   * weights, `impostor::start` (or `start_axis`, for a tree: from where the
   * ray passes its trunk's line) the pixel's ray on the subject,
   * `impostor::refine` steps it to the depth a view records there, so the
   * three are sampled at one surface point and blend without doubling,
   * `impostor::uv` is that point in the view, `impostor::normal` its baked
   * normal in the subject's frame and `impostor::lod` the mip a pixel spans.
   *
   * The textures (each `layers` = grid * grid views of size x size, view v
   * at layer v; Float32Array 0-1, as setShaderTexture takes them):
   *  - `albedo`: rgb the albedo's square root, a the coverage (the share of
   *    the texel's samples the subject covers);
   *  - `surface`: x, y the normal in the view's image (0.5 + 0.5 n; it faces
   *    the view's camera), z the depth (0 at `radius` toward the view's
   *    camera, 1 at `radius` behind the centre), w the `aux` view;
   *  - `masks`: the `masks` views, one a channel (null with none).
   * A texel the subject does not reach holds what the covered texel nearest
   * it does, so filtering across an outline brings in nothing foreign.
   *
   * @example
   *   const imp = bake.bakeImpostor({ center: [0, 4, 0], radius: 6, aux: 'leaf' });
   *   node.setShaderTexture('albedo', imp.textures.albedo);
   *   node.setShaderTexture('surface', imp.textures.surface);
   * @param {{center?: number[], radius: number, grid?: number, size?: number, supersample?: number, aux?: string|null, masks?: string[]}} opts
   *   `center` and `radius`: the sphere the views frame (the subject's
   *   bounds). `grid` (8) views a side; `size` (256) texels a view;
   *   `supersample` (2) captures each texel as that many samples a side.
   *   `aux` ('sky_visibility'): the debug view kept in surface.w. `masks`: up
   *   to four more debug views.
   * @returns {{grid: number, size: number, layers: number, center: number[], radius: number,
   *   extent: number[], meanAlbedo: number[], coverage: number,
   *   albedo: Float32Array, surface: Float32Array, masks: ?Float32Array,
   *   textures: {albedo: Object, surface: Object, masks: ?Object}}}
   *   `extent`: how far the subject reaches in any view, in radii: across
   *   (either side of the centre), down and up (the quad that holds it from
   *   every direction). `textures`: each array as a setShaderTexture
   *   description (mipmapped, 'unorm8').
   */
  bakeImpostor(opts) {}

  /**
   * Inspection: from the next render on, each render's depth and result are
   * read back with it (in its own submission, no extra one) along with its
   * camera on the body, for inspectFrame(). A tool for finding what changes
   * on the world between frames that should not: pops, morphs, surfaces
   * that vanish. Costs a readback a frame; off by default. Turning it on or
   * off forgets the render compared against.
   * @param {boolean} on
   */
  setInspect(on) {}

  /**
   * The last render compared with the one inspected before it. Every pixel's
   * point on the body (from its depth and the render's camera) is carried to
   * where it lands in the earlier render and compared there:
   * - `same`: the earlier render saw that surface there (within ~2.5 pixel
   *   footprints); its normal (from the depth) and luma are compared
   *   (`normalDeg`, `normalMoved` past 15°, `luma`, `lumaMoved` past 0.08).
   * - `rose`: something now stands in front of what was seen there;
   *   `sank`: what was seen there is gone from in front (disocclusion too).
   * - `appeared`: a surface where sky was; `vanished`: sky where a surface
   *   was; `newView`: outside the earlier view; `sky`: sky in both
   *   (`skyLuma`, its luma change: clouds against the sky).
   * Fractions are of all the pixels. The camera's `turnDeg`, signed
   * `rollDeg` and `travel` (m) between the two renders; `medianDist` (m) of
   * the surfaces, and `nearDist` (m) their tenth nearest (a tenth of them
   * nearer: how cluttered the view is close by); `lumaSpread` the frame's
   * luma's standard deviation (0 .. 0.5: near 0 a blank view, the eye inside
   * a cloud or a fog). `bands`: four bands top
   * to bottom, each `moved`
   * (rose + sank + appeared + vanished), `normalMoved` and `lumaMoved` as
   * fractions of the band's pixels.
   *
   * With `image`, `.image` is that picture of the render (top-down RGBA,
   * `width` x `height`):
   * - `'change'`: over a dim copy of the frame, red = normal change (full
   *   at 20°), green = luma change (full at 0.15), blue = rose, magenta =
   *   sank, cyan = appeared, orange = vanished.
   * - `'normals'`: the depth's normals in the camera's axes (x right, y up,
   *   z toward the eye) as rgb = n * 0.5 + 0.5; sky black.
   *
   * Draws a frame a flush left pending first, like every read. null when
   * inspection is off or nothing was rendered since the last call; the
   * first call after setInspect has `compared` false.
   * @param {{ image?: 'change' | 'normals' }} [opts]
   * @returns {?{ width: number, height: number, compared: boolean, same: number,
   *   rose: number, sank: number, appeared: number, vanished: number,
   *   newView: number, sky: number, normalDeg: number, normalMoved: number,
   *   luma: number, lumaMoved: number, skyLuma: number, turnDeg: number,
   *   rollDeg: number, travel: number, medianDist: number, nearDist: number,
   *   lumaSpread: number, bands: { moved: number, normalMoved: number, lumaMoved: number }[],
   *   image?: Uint8Array }}
   * @example
   * scene.setInspect(true);
   * // ... per frame, after advancing time:
   * const s = scene.inspectFrame({ image: 'change' });
   * if (s && s.compared && s.rose + s.sank > 0.02) console.log('a pop at', t);
   */
  inspectFrame(opts) {}

  /**
   * Inspection as a recording: the renders `keepInspect` names are written
   * to `path` (replaced), each its depth, luma and camera, cut `scale`
   * times each way (default 2), by a thread of the engine's own while the
   * scene goes on; nothing is compared until `inspectRecording` asks. A
   * frame kept costs a few ms of the CPU, so a flight records at its own
   * pace, and the recording can be asked again without flying. Each render
   * is copied out while a recording goes on, as with setInspect. Throws when
   * the file cannot be made.
   * @param {string} path a real filesystem path (bro.resolvePath)
   * @param {{ scale?: number }} [opts]
   * @example
   * scene.recordInspect(bro.resolvePath('/app/captures/run.inspect'));
   * // ... per frame, after advancing time:
   * scene.keepInspect();
   * // ... then
   * scene.stopInspectRecording();
   * const { frames } = scene.inspectRecording(bro.resolvePath('/app/captures/run.inspect'));
   * frames.forEach((s, i) => { if (s.compared && s.rose + s.sank > 0.02) console.log('a pop at frame', i); });
   */
  recordInspect(path, opts) {}

  /**
   * Keep the last render in the recording (recordInspect). False when none
   * is going on, or nothing was rendered since the last one kept.
   * @returns {boolean}
   */
  keepInspect() {}

  /**
   * Finish the recording: what was kept written, the file closed.
   * @returns {number} the frames kept
   */
  stopInspectRecording() {}

  /**
   * Every frame of a recording (recordInspect) compared with the one kept
   * before it, as inspectFrame compares two renders (the first frame's
   * `compared` false), the frames shared out over the CPU's threads. With
   * `image`, `images` holds that picture of each of `frames` (indices into
   * the recording), at the recording's size. Throws when the file is not a
   * recording.
   * @param {string} path
   * @param {{ image?: 'change' | 'normals', frames?: number[] }} [opts]
   * @returns {{ frames: Object[], images?: (Uint8Array|null)[] }}
   */
  inspectRecording(path, opts) {}

  /**
   * @returns {Object}
   */
  asTexture() {}

  /**
   * @param {boolean} bind
   */
  bindAudioListenerToCamera(bind) {}

  /**
   * @param {Object} aiWorld
   * @param {Object} [opts]
   */
  attachAIWorld(aiWorld, opts) {}

  detachAIWorld() {}

}

