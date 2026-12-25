/**
 * @fileoverview bro.audio - Physical world audio: AV-sync timeline, physical
 * material library & size laws, persistent excitation-driven emitters, Box3D
 * physics bridge, GPU excitation streams (`std::audio`), world acoustics
 * (graded occlusion, image-source early reflections, environment reverb), and
 * deterministic offline capture & replay.
 *
 * Apps declare what objects are made of (`material: 'concrete' | 'steel' | ...`)
 * and bind physics worlds or GPU excitation streams; the engine owns voice
 * budgeting, virtualization, regional clustering, timing, and loudness.
 *
 * @example
 * const ctx = new AudioContext();
 * const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
 * bro.audio.bindWorld(world);
 * world.addBox({ position: [0, -0.5, 0], half: [10, 0.5, 10], mass: 0, material: 'concrete' });
 * world.addBox({ position: [0, 3, 0], half: [0.4, 0.4, 0.4], mass: 4, material: 'steel' });
 */

/**
 * Persistent physical sound emitter handle returned by `bro.audio.createEmitter`.
 */
class AudioEmitter {
  /** @type {number} */
  id = 0;

  /**
   * Inject a sample-timed physical excitation into this emitter's persistent voice.
   * Without `opts.simTime` it is stamped with the time the emitter's clock draws now.
   * `'slide'`/`'scrape'` and `'roll'` set a level that holds until set again: send
   * magnitude 0 to stop one. The other kinds are single strikes.
   * @param {'impact'|'slide'|'scrape'|'roll'|'fracture'|'break'|'blast'|number} kind
   * @param {number} magnitude  Excitation intensity (>= 0).
   * @param {{simTime?: number, contactHardness?: number, strikerMaterial?: string, speed?: number, point?: number[]}} [opts]
   */
  excite(kind, magnitude, opts) {}

  /**
   * Update emitter world position `[x, y, z]` and optional linear velocity `[vx, vy, vz]`.
   * @param {number[]} position
   * @param {number[]} [velocity]
   */
  setPose(position, velocity) {}

  /**
   * Change emitter material by name (updates resonant parameters live without resetting state).
   * @param {string} material
   */
  setMaterial(material) {}

  /**
   * Update characteristic size (metres), shape class, and mass (kg).
   * @param {number} size
   * @param {'box'|'slab'|'rod'|'sphere'|'capsule'|'mesh'} [shape='box']
   * @param {number} [mass=1]
   */
  setGeometry(size, shape, mass) {}

  /**
   * Current graded acoustic occlusion in `[0..1]` computed by world acoustics.
   * @returns {number}
   */
  occlusion() {}

  /**
   * Current environment reverb send amount in `[0..1]`.
   * @returns {number}
   */
  reverbSend() {}

  /** Destroy this emitter and release its pooled voice slot. */
  destroy() {}
}

/**
 * One multi-buffered slot returned by `GpuAudioStream.beginSlot()`.
 */
class GpuAudioSlot {
  /** @type {number} */
  index = 0;
  /** Device buffer for discrete excitation records (`rw_store<f32, 1>`). @type {object} */
  ex = null;
  /** Device buffer for header + 128 fixed-point cluster buckets (`rw_store<i32, 1>`). @type {object} */
  exc = null;

  /**
   * Dispatch `k_audio_reset` on the active compute stream (main or inside
   * `bro.kernel.background(...)`) to clear counters/clusters and upload the
   * current listener position.
   * @returns {boolean}
   */
  reset() {}
}

/**
 * GPU simulation excitation stream created by `bro.audio.createGpuStream`.
 * Runs dual top-K + 128-bucket cluster compaction on Vulkan and harvests
 * asynchronously via `readLater` without stalling the frame.
 */
class GpuAudioStream {
  /** @type {number} */
  clock = 0;
  /** @type {number} */
  maxDiscrete = 2048;
  /** @type {number} */
  topK = 256;

  /**
   * Acquire a free slot from the 4-slot ring (`null` if all 4 are in flight).
   * @returns {GpuAudioSlot|null}
   */
  beginSlot() {}

  /**
   * Compact `slot` (top-K discrete + fold runners-up into clusters) and queue
   * an async host readback.
   * @param {number|GpuAudioSlot} slot
   * @returns {boolean}
   */
  submitSlot(slot) {}

  /**
   * Harvest any completed async readbacks into `WorldAudio` (also runs automatically each frame).
   * @returns {number} Number of batches harvested.
   */
  poll() {}

  /**
   * Register persistent physical metadata for a GPU simulation body ID.
   * @param {number} bodyId
   * @param {{material?: string, size?: number, mass?: number, shape?: string}} info
   */
  setBodyInfo(bodyId, info) {}

  /**
   * Inherit material and metadata from `parentId` onto a newly fractured `childId`.
   * @param {number} childId
   * @param {number} parentId
   * @param {{material?: string, size?: number, mass?: number, shape?: string}} [overrides]
   * @returns {boolean} True when `parentId` was registered.
   */
  inheritBody(childId, parentId, overrides) {}

  /**
   * Stream throughput & energy-conservation telemetry.
   * @returns {{submittedBatches: number, harvestedBatches: number, totalSubmittedGpu: number,
   *            totalDiscreteHarvested: number, totalClusterEvents: number,
   *            totalClusterBucketsUsed: number, totalClusterEnergy: number, trackedBodies: number}}
   */
  stats() {}

  /** Release GPU buffers and owned emitters. */
  destroy() {}
}

/**
 * Direct GPU-to-acoustics occupancy voxel scanner created by
 * `bro.audio.createGpuOccupancyScanner`. Dispatches Vulkan clear/splat compute
 * kernels into a 2-slot ring and harvests asynchronously via `readLater` into
 * `WorldAcoustics`.
 */
class GpuOccupancyScanner {
  /**
   * Clear a free occupancy voxel buffer slot (`OCC: rw_store<i32, 1>`) for custom GPU splatting.
   * @returns {{OCC: object, index: number}|null}
   */
  begin() {}

  /**
   * Splat an array of `[x, y, z, radius]` float spheres from `posRadBuffer` into the active slot.
   * @param {object} posRadBuffer  `bro.kernel` `KernelBuffer` of `4 * count` floats
   * @param {number} count
   * @returns {boolean}
   */
  splatSpheres(posRadBuffer, count) {}

  /**
   * Queue a non-blocking async host readback for the active occupancy slot.
   * @returns {boolean}
   */
  submit() {}

  /**
   * Convenience one-liner: `begin()` -> `splatSpheres(posRadBuffer, count)` -> `submit()`.
   * @param {object} posRadBuffer
   * @param {number} count
   * @returns {boolean}
   */
  scanSpheres(posRadBuffer, count) {}

  /**
   * Harvest any completed readbacks into `WorldAcoustics` (also runs automatically each frame).
   * @returns {number}
   */
  poll() {}

  /**
   * @returns {{submittedScans: number, harvestedScans: number, occupiedCells: number, totalCells: number}}
   */
  stats() {}

  /** Release GPU voxel buffers and clear the acoustics occupancy grid. */
  destroy() {}
}

/**
 * Engine-owned physical audio namespace (`bro.audio`).
 */
const bro_audio = {
  // ── AV-Sync Timeline ───────────────────────────────────────────────────

  /**
   * Register a simulation draw clock with optional `simLead` (seconds) to cover
   * async GPU readback latency.
   * @param {string} name
   * @param {{simLead?: number}|number} [opts]
   * @returns {number} Clock ID.
   */
  registerClock(name, opts) {},

  /** @param {number} clockId */
  unregisterClock(clockId) {},

  /**
   * Publish the simulation time currently being drawn for `clockId`.
   * @param {number} clockId
   * @param {number} simTimeSeconds
   */
  setClockTime(clockId, simTimeSeconds) {},

  /**
   * Update the lead window (seconds) for `clockId`.
   * @param {number} clockId
   * @param {number} simLeadSeconds
   */
  setClockLead(clockId, simLeadSeconds) {},

  /**
   * List registered simulation draw clocks.
   * @returns {Array<{id: number, name: string, simTime: number, simLead: number}>}
   */
  clocks() {},

  /**
   * Compute the exact engine audio sample to emit a sound stamped at `simTime`.
   * @param {{clock?: number, simTime: number, distance?: number, speedOfSound?: number}} opts
   * @returns {{emitSample: number, idealEmitSample: number, emitTime: number,
   *            predictedDisplayMs: number, lateMs: number, hardwareFloorMs: number,
   *            pipelineLateMs: number, eventId: number}|null}
   */
  scheduleTime(opts) {},

  /**
   * Recent AV-sync trace entries (up to `maxEntries`, default 256).
   * @param {number} [maxEntries=256]
   * @returns {Array<{eventId: number, clockId: number, targetFrame: number, simTime: number,
   *                  predictedDisplayMs: number, actualDisplayMs: number, distanceM: number,
   *                  propagationDelayMs: number, idealEmitSample: number, actualEmitSample: number,
   *                  earOffsetMs: number, hardwareFloorMs: number, lateMs: number, pipelineLateMs: number}>}
   */
  syncTrace(maxEntries) {},

  /** Clear recorded AV-sync trace entries and latency histograms. */
  clearSyncTrace() {},

  /**
   * Aggregate AV-sync telemetry & lateness histograms.
   * @returns {{totalScheduled: number, lateEvents: number, pipelineLateEvents: number,
   *            lastDisplayLeadMs: number, lastTotalAudioLatencyMs: number,
   *            injectedGpuLatencyMs: number, lateHist: object, pipelineLateHist: object}}
   */
  timelineStats() {},

  // ── Physical Materials & Emitters ──────────────────────────────────────

  /**
   * Register or override a physical acoustic material (optionally inheriting from `base`).
   * Built-ins: `'concrete'`, `'stone'`, `'steel'`, `'sheet_metal'`, `'glass'`,
   * `'wood'`, `'asphalt'`, `'earth'`, `'plastic'`, `'rubber'`. `loudnessDb` is the material's
   * level at 1 m against the others, applied whole: -120 silences its bodies.
   *
   * A material with `stopWeight` > 0 makes a compact body ('sphere', 'box' or
   * 'capsule') with mass heard stopping, as a solid stone is: the contact time follows
   * from the body's size and mass, `youngPa` (Young's modulus, against a concrete
   * floor at 3 m/s) and the pressure past which the contact crushes (`yieldPa`, or
   * the concrete floor's 120 MPa if lower), which lengthens it. The stop is the
   * body's velocity change radiated as a sphere on a rigid floor; the body's lowest
   * mode is a solid's (0.845 of its shear wave speed, from `youngPa` and `density`,
   * over its size), and its modes and click are weighed by the contact force's
   * spectrum at their frequencies, so a long contact barely rings them;
   * `transientCutoffHz` is then the click's corner for a 1 ms contact. A static
   * body (mass 0), a slab, rod or mesh, or any body of a material with `stopWeight`
   * 0 has no stop. Among the built-ins `'stone'`, `'steel'`, `'glass'` and `'wood'`
   * have one. A stop voice is levelled to the same body's static voice: measured on a
   * low-priority thread from when an emitter that stops is made or the material first
   * stops, over sizes 0.05-6.4 m and masses 0.001-10x
   * the solid's (each hit before that measures its own size and mass), its loudness
   * is brought to the static's but its peak never above it, so `stopWeight` sets the
   * stop's share of the hit, not its level.
   * @param {string} name
   * @param {{base?: string, archetype?: 'modal'|'masonry'|'sheet'|'brittle',
   *          hardness?: number, density?: number, baseFreqHz?: number,
   *          damping?: number, loudnessDb?: number, modalWeight?: number,
   *          transientWeight?: number, transientCutoffHz?: number,
   *          scrapeCutoffHz?: number, scrapeQ?: number, rollCutoffHz?: number,
   *          fractureCutoffHz?: number, nonlinearity?: number, crackleRateHz?: number,
   *          youngPa?: number, yieldPa?: number, stopWeight?: number}} desc
   * @returns {number} Material ID.
   */
  registerMaterial(name, desc) {},

  /**
   * Switch world spatialization between binaural HRTF (`'hrtf'`, default) and
   * head-shadow equal-power (`'head_shadow'`).
   * @param {'hrtf'|'head_shadow'} mode
   */
  setSpatialMode(mode) {},

  /** @returns {'hrtf'|'head_shadow'} */
  getSpatialMode() {},

  /** @returns {string[]} Registered material names. */
  materials() {},

  /**
   * Create a persistent physical sound emitter. `mass` (kg, default 1; 0 for a
   * static body) sets how long its strikes' contacts last where its material has a
   * stop (see `registerMaterial`).
   * @param {{material?: string, size?: number, mass?: number,
   *          shape?: 'box'|'slab'|'rod'|'sphere'|'capsule'|'mesh',
   *          position?: number[], velocity?: number[], clock?: number}} [opts]
   * @returns {AudioEmitter|null}
   */
  createEmitter(opts) {},

  // ── Physics & GPU Simulation Bridges ───────────────────────────────────

  /**
   * Automatically map Box3D contacts (impacts, sliding, rolling) and Structure
   * fractures from `world` into physical audio excitations. The hits and
   * fractures of every step since the last frame are heard, each stamped on
   * `opts.clock`: the clock's drawn time less how long before the world's newest
   * step its step ended.
   * @param {object} world  `bro.dynamics.World`
   * @param {{clock?: number}} [opts]
   * @returns {boolean}
   */
  bindWorld(world, opts) {},

  /** @param {object} world */
  unbindWorld(world) {},

  /**
   * Assign or change the physical material of a body in a `World`.
   * @param {object} world
   * @param {number} bodyId
   * @param {string} material
   */
  setBodyMaterial(world, bodyId, material) {},

  /**
   * Assign or change the physical material of a `bro.dynamics.Structure`.
   * @param {object} structure
   * @param {string} material
   */
  setStructureMaterial(structure, material) {},

  /**
   * Create a GPU excitation stream for `brokernel` simulations importing `std::audio`.
   * @param {{clock?: number, maxDiscrete?: number, topK?: number,
   *          clusterCellSize?: number, minAudible?: number,
   *          smallClusterThreshold?: number}} [opts]
   * @returns {GpuAudioStream|null}
   */
  createGpuStream(opts) {},

  // ── World Acoustics ────────────────────────────────────────────────────

  /**
   * Bind a `SceneGraph` for graded BVH occlusion, image-source early reflections,
   * and environment reverb probing.
   * @param {object} scene
   * @returns {boolean}
   */
  bindScene(scene) {},

  /** Unbind the explicitly bound acoustics scene. */
  unbindScene() {},

  /**
   * Provide (or clear with `null`) a coarse 3D occupancy grid (e.g. from a GPU sim)
   * for occlusion and reflection rays.
   * @param {{origin: number[], cellSize: number, dims: number[], data: Uint8Array|number[]}|null} grid
   * @returns {boolean}
   */
  setOccupancyGrid(grid) {},

  /**
   * Create a direct GPU-to-acoustics occupancy voxel scanner that splats GPU
   * simulation bodies into a 3D occupancy grid and syncs asynchronously into
   * `WorldAcoustics` without blocking the frame.
   * @param {{origin?: number[], cellSize?: number, dims?: number[]}} [opts]
   * @returns {GpuOccupancyScanner|null}
   */
  createGpuOccupancyScanner(opts) {},

  /**
   * Configure world acoustics ray budget and reflection/reverb scaling.
   * @param {{enabled?: boolean, rayBudget?: number, reflectionGain?: number,
   *          reverbGain?: number, maxReflectionDistance?: number}} opts
   */
  setAcoustics(opts) {},

  /**
   * Current world acoustics state, Eyring/Sabine RT60 room reverb metrics, and
   * per-frame raycast & diffraction telemetry.
   * @returns {{enabled: boolean, environment: 'open'|'street_canyon'|'interior'|'canopy',
   *            reverbSend: number, roofShelter: number, rt60Sec: number, roomSize: number,
   *            hfDamping: number, meanFreePathM: number, enclosure: number, geometryGen: number,
   *            raysCastLastFrame: number, activeReflectionTaps: number, meanOcclusion: number,
   *            diffractedEmitters: number, meanDiffractionDeltaM: number}}
   */
  acousticsStats() {},

  /**
   * Current spherical environment probe state (Eyring/Sabine `rt60Sec`, `roomSize`,
   * `hfDamping`, `meanFreePathM`, `enclosure`, `roofShelter`, and `reverbSend`).
   * @returns {{environment: 'open'|'street_canyon'|'interior'|'canopy',
   *            rt60Sec: number, roomSize: number, hfDamping: number,
   *            meanFreePathM: number, enclosure: number, roofShelter: number, reverbSend: number}}
   */
  environmentState() {},

  /**
   * Bind a `bro.voxeldag` world (or `VoxelWorldNode`) so live voxel carves and solid
   * placements automatically trigger procedural fracture/impact excitations at the exact
   * 3D cell position and invalidate acoustics caches immediately.
   * @param {object} voxelWorldOrNode
   * @param {{material?: string, gain?: number}} [opts]
   * @returns {{listenerId: number, count: function(): number, unbind: function(): void}}
   */
  bindVoxelWorld(voxelWorldOrNode, opts) {},

  // ── Budgeting, Listener & Deterministic Replay ─────────────────────────

  /**
   * Configure engine-owned voice, CPU, and clustering budgets.
   * @param {{maxVoices?: number, maxClusters?: number, cpuShare?: number,
   *          clusterCellSize?: number, clusterDistance?: number, maxDistance?: number}} opts
   */
  setBudget(opts) {},

  /**
   * Set listener pose `[x, y, z]`, forward, up, and optional velocity.
   * @param {number[]} position
   * @param {number[]} [forward]
   * @param {number[]} [up]
   * @param {number[]} [velocity]
   */
  setListener(position, forward, up, velocity) {},

  /**
   * Live emitter manager & voice budget telemetry.
   * @returns {{activeVoices: number, virtualEmitters: number, clusteredVoices: number,
   *            totalEmitters: number, droppedExcitations: number, pooledSlots: number,
   *            promotedFromVirtual: number, estimatedCpuLoad: number,
   *            buses: {impacts: number, continuous: number, fracture: number, clusters: number, reverb: number}}}
   */
  stats() {},

  /** Begin recording all physical excitations into a deterministic replay capture. */
  startCapture() {},

  /**
   * Stop recording and return the captured excitation stream.
   * @returns {{startSimTime: number, listener: number[], events: Array<object>}}
   */
  stopCapture() {},

  /**
   * Deterministically render a captured excitation stream offline to mono or
   * stereo binaural HRTF PCM (directly scorable by `bro.ear.measure` / `bro.ear.spatial` / CLAP).
   * `quality`: `'auto'` (default: cached 3D continuum/FEM pairwise impact bank for massed bodies +
   * multi-stage fracture cascades), `'film'` (force cached 3D continuum/FEM on all non-static impacts),
   * or `'realtime'` (strictly the 16-mode realtime `SynthGraph` voices).
   * @param {{startSimTime: number, listener: number[], events: Array<object>}} capture
   * @param {{duration?: number, sampleRate?: number, speedOfSound?: number,
   *          refDistance?: number, compiled?: boolean, listener?: number[],
   *          stereo?: boolean, channels?: number, acoustics?: boolean,
   *          quality?: 'auto'|'film'|'realtime',
   *          listenerForward?: number[], listenerUp?: number[]}} [opts]
   * @returns {{samples: Float32Array, sampleRate: number, channels: number}|null}
   */
  renderReplay(capture, opts) {},

  /**
   * Caption what the app plays, for a viewer who can't hear it: a line of
   * speech with its speaker, or a sound described (`sound: true`, "door
   * slams"). When the viewer turns captions on (Preferences > Audio >
   * Captions) the engine shows it over the app for its time, by default long
   * enough to read (1.5 s plus 60 ms a character, at most 8 s); six at most
   * show, the oldest going first. A line with a world `position` shows the
   * direction it came from, from the listener (the audio listener's pose),
   * and with sound indicators on marks that direction at the screen's edge.
   * Caption whether or not they show: the viewer may turn them on at any
   * time. Returns the line's id (0 for empty text).
   * @param {string} text
   * @param {{speaker?: string, sound?: boolean, position?: number[], duration?: number}} [opts]
   *   `duration` in ms, on the app's clock.
   * @returns {number}
   * @example
   * bro.audio.caption('Over here!', { speaker: 'Mara', position: mara.position });
   * bro.audio.caption('glass shatters', { sound: true, position: [4, 1, -2] });
   */
  caption(text, opts) {},

  /**
   * Take a caption down before its time (speech cut off).
   * @param {number} id  What `caption` returned.
   */
  endCaption(id) {},

  /**
   * Whether the viewer shows captions (`captions.show`): an app with
   * subtitles of its own can leave them to the engine's. Read-only.
   * @type {boolean}
   */
  captionsWanted: false,
};

/** @namespace bro */
bro.audio = bro_audio;
