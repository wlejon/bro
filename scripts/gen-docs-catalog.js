// Generate docs/catalog.json from live docs/, system/skeletons/, scripts/repos.txt,
// and docs/ecosystem.md.
//
// Usage:
//   bronze run scripts/gen-docs-catalog.js             # write docs/catalog.json
//   bronze run scripts/gen-docs-catalog.js -- --check  # exit 1 if out of sync or missing files
//
// Either way it fails when a docs/*-api.js whose first comment lists its calls leaves one out.

import { generateBroDts } from './gen-bro-dts.js';

function findRepoRoot() {
  let dir = Bronze.path.resolve(Bronze.cwd());
  for (let i = 0; i < 6; i++) {
    if (Bronze.fs.isDir(Bronze.path.join(dir, 'docs')) &&
        Bronze.fs.exists(Bronze.path.join(dir, 'scripts', 'repos.txt'))) {
      return dir;
    }
    const parent = Bronze.path.dirname(dir);
    if (!parent || parent === dir) break;
    dir = parent;
  }
  return Bronze.path.resolve(Bronze.cwd());
}

const ROOT = findRepoRoot();
const DOCS_DIR = Bronze.path.join(ROOT, 'docs');
const SKELETONS_DIR = Bronze.path.join(ROOT, 'system', 'skeletons');
const REPOS_TXT = Bronze.path.join(ROOT, 'scripts', 'repos.txt');
const ECOSYSTEM_MD = Bronze.path.join(DOCS_DIR, 'ecosystem.md');
const CATALOG_OUT = Bronze.path.join(DOCS_DIR, 'catalog.json');

const lexCmp = (a, b) => (a < b ? -1 : a > b ? 1 : 0);

const GUIDE_ORDER = [
  ['getting-started.md', 'Install nightly, run Workshop examples, scaffold and ship your first app'],
  ['apps.md', 'Folder apps: manifest, command line, per-app dirs, permissions, install'],
  ['projects.md', 'Built-in project manager and starter skeletons'],
  ['hot-reload.md', 'Hot reload: edit loop, file watcher, F5 refresh'],
  ['headless.md', 'Headless mode: globals, input sim, virtual time, screenshots'],
  ['inspect.md', 'DOM inspector, useful in headless and windowed mode'],
  ['agent-control.md', 'bro-ctl: local control socket for screenshots, input, eval, recordings'],
  ['agent-view.md', 'Agent view: element-handle UI inspection and control via bro-ctl view'],
  ['agent-inbox.md', 'Agent inbox: bro-ctl ask / inbox commands across apps or --remote'],
  ['acuity.md', 'Measured visual acuity limits when a coding agent inspects rendered images'],
  ['settings.md', 'Settings system: defaults, overrides, action binding'],
  ['system-panels.md', 'System panels: __bro bridge, panel authoring, PanelLayout'],
  ['screen-capture.md', 'Screen capture across platforms and KMS scanout under bro --drm'],
  ['embedding.md', 'Linking libbro / bro_engine into your own executable'],
  ['build-options.md', 'Build options: platform availability and CMake knobs'],
  ['code-cache.md', 'Compiled IL cache: storage format, location, cache keys'],
  ['compile-progress.md', 'Compilation progress indicators and styling'],
  ['coverage.md', 'OpenCppCoverage line-coverage reports'],
  ['perf-ratchet.md', 'Performance regression ratchet and benchmark thresholds'],
  ['ecosystem.md', 'Every repo in the bro family: roles, dependencies, platforms'],
  ['multi-repo-workflow.md', 'Working across bro and its sibling repos'],
];

// Curated grouping & concise descriptions for API files. Any newly added docs/*.js
// file is still indexed automatically by extracting its top comment summary.
const API_GROUPS = [
  ['Web platform', [
    ['brokit-api.js', 'fs, fetch, crypto, WebSocket, streams, storage'],
    ['worker-api.js', 'Worker: web worker threads'],
    ['image-api.js', 'bro.image: CPU typed-array kernels (decode, geometry, color, preproc)'],
    ['image-gpu-api.js', "bro.image.gpu: brokernel GPU colormap / fbm2D renderer on a 'kernel' canvas"],
    ['imagebitmap-api.js', 'ImageBitmap / createImageBitmap'],
    ['file-api.js', 'Blob / File, FileReader, URL.createObjectURL'],
    ['file-system-api.js', 'File and folder handles, pickers, navigator.storage (private files)'],
    ['service-worker-api.js', 'SharedWorker, service workers, caches (CacheStorage), navigator.locks'],
    ['clipboard-api.js', 'navigator.clipboard, ClipboardItem, and copy/cut/paste events'],
    ['video-api.js', '<video> playback, VideoEncoder (WebM or MP4), GifEncoder'],
    ['media-session-api.js', "navigator.mediaSession: the desktop's Now Playing and the media keys"],
    ['video-output-api.js', "bro.video.output: viewer video output settings, picture/color-vision pass, and device capabilities"],
    ['media-api.js', 'VideoEncoder, GifEncoder, and bro.media (peaks, thumbnails, probe, tags)'],
    ['media-devices-api.js', 'navigator.mediaDevices: microphones and outputs, getUserMedia, echo cancellation, levels, setSinkId'],
    ['media-recorder-api.js','MediaRecorder, MediaStream and its tracks, captureStream() of canvases and media elements'],
    ['media-source-api.js', 'MediaSource and SourceBuffer: WebM and fragmented MP4 in pieces, for a <video> or <audio> to play'],
    ['media-tracks-api.js', 'audioTracks and videoTracks: which sound and which pictures of a file or a MediaSource play'],
    ['media-capabilities-api.js', 'navigator.mediaCapabilities: what plays smoothly here, and getVideoPlaybackQuality(), the pictures dropped'],
    ['text-track-api.js','Text tracks: subtitles and captions over a video, <track>, WebVTT and SRT, VTTCue, ::cue'],
    ['webcodecs-api.js', 'WebCodecs: VideoFrame, AudioData, the video and audio encoders and decoders, ImageDecoder'],
    ['webrtc-api.js', 'WebRTC: RTCPeerConnection, data channels, and tracks sent and received'],
    ['camera-api.js', 'bro.camera: cameras, their pictures with when each was taken, and cameras the program feeds'],
    ['broadcast-api.js', 'bro.broadcast: alpha-capable outbound video stream publishing (PipeWire / OBS)'],
    ['iframe-api.js', '<iframe src=dir>: isolated sub-document'],
    ['appview-api.js', '<appview src=dir>: inline child app compartment with capability prompts'],
    ['window-api.js', 'bro.window: multi-window, borderless, displays'],
    ['matchmedia-api.js', 'window.matchMedia: MediaQueryList + change events'],
    ['web-animations-api.js', 'element.animate(): WAAPI subset'],
    ['view-transitions-api.js', 'document.startViewTransition: animated changes of the page, the ::view-transition pseudo-elements'],
    ['pointer-api.js', 'Pointer + Touch Events: capture, compat synthesis, pointer lock'],
    ['fullscreen-api.js', 'requestFullscreen: one element over the whole screen, :fullscreen'],
    ['presence-api.js', 'Wake lock, IdleDetector, the app badge, screen.orientation, navigator.permissions'],
    ['cookies-api.js', 'document.cookie and cookieStore'],
    ['broadcast-channel-api.js', 'BroadcastChannel: one message to every page and worker of the app'],
    ['devices-api.js', 'Serial ports, HID, MIDI and Bluetooth LE devices, and loopbacks a program makes (bro.devices)'],
    ['gamepad-api.js', 'Gamepad API: snapshots, rumble, action bindings'],
    ['time-api.js', 'bro.time: global pause + timescale'],
    ['locale-api.js', "bro.locale: the viewer's language, region, clock, units; Intl's default"],
    ['spelling-api.js', "bro.spelling: the system's spell checker: the words that are wrong, and what they may have been meant to be"],
    ['pdf-api.js', 'bro.pdf.print and window.print: a page or an element to a PDF, with real text and vector shapes; bro.pdf.pages: the pages an element on the screen would have in print, kept while it is edited; bro.pdf.validate: a PDF held to PDF/A-2 and PDF/UA-1, clause by clause'],
    ['pdf-read-api.js','bro.pdf.open: what a PDF says (text, tables, search, fields) and its pages drawn; forms filled, annotations, redaction, pages arranged and joined, saved; bro.pdf.view shows one'],
    ['ocr-api.js', 'bro.ocr.read: the printed text in a scan, a screenshot or the window itself: words with boxes and confidence, lines, tables, Markdown'],
    ['abort-api.js', 'AbortController & AbortSignal: cancellation primitives'],
    ['canvas-api.js', 'HTMLCanvasElement & CanvasRenderingContext2D'],
    ['webgl2-api.js', 'WebGL2RenderingContext: 3D hardware-accelerated graphics'],
    ['webgpu-api.js', "WebGPU: navigator.gpu, devices, pipelines, compute, canvas.getContext('webgpu')"],
    ['custom_elements-api.js', 'customElements: custom element registry and lifecycle'],
    ['form-controls-api.js', 'Date, month, week and time inputs and their pickers, showPicker, folders in a file input, labels'],
    ['scheduler-api.js', 'scheduler.postTask and yield, TaskController priorities, isInputPending'],
    ['popover-api.js', 'Popovers (auto, hint, manual), and interestfor: what a button or a link shows when it is rested on'],
    ['close-watcher-api.js', "CloseWatcher: Escape for the page's own panels, and a dialog's closedby"],
    ['navigation-api.js', 'navigation: the navigate event and intercept(), history entries, traverseTo'],
    ['sanitizer-api.js', 'Sanitizer, setHTML and Document.parseHTML: markup without what could run'],
    ['performance-api.js', 'performance marks and measures, PerformanceObserver and what the engine measures of a page'],
    ['speech-synthesis-api.js', "speechSynthesis: speak with the operating system's voices"],
    ['trusted-types-api.js', 'trustedTypes: policies for the strings that become markup or code'],
    ['cssom-api.js', 'CSSOM: document.styleSheets, CSSStyleSheet, adoptedStyleSheets, rules'],
    ['domparser-api.js', 'DOMParser: XML / HTML string to document tree'],
    ['geometry-api.js', 'DOMRect, DOMPoint, DOMMatrix, DOMQuad'],
    ['svg-api.js', 'SVG: animation (SMIL), the SVG DOM, geometry and text methods'],
    ['lottie-api.js', 'bro.lottie: Lottie animations (JSON and .lottie) played on a canvas, in an element or as <bro-lottie>'],
    ['events-api.js', 'EventTarget, Event, CustomEvent: DOM event dispatch'],
    ['intl-api.js', 'Intl: DateTimeFormat, NumberFormat, Collator'],
    ['text-api.js', 'bro.text: text shaping cluster map, caret positioning & UAX #9 bidi diagnostics'],
    ['server-api.js', 'bro.server: dedicated server & worker host runtime control'],
  ]],
  ['Graphics & 3D', [
    ['scene-api.js', '3D scene graph: SceneGraph, node core, cameras, render settings'],
    ['scene-nodes-api.js', 'Scene node types: meshes, splats, shapes, sprites, particles, decals, probes'],
    ['scene-capture-api.js', 'SceneGraph tensor raycasting and GPU frame/G-buffer tensor capture extensions'],
    ['scene-splat-api.js', 'GPU-resident zero-copy GaussianSplatNode buffer binding extensions'],
    ['vegetation-api.js', 'Vegetation records and their wind sway (setVegetation)'],
    ['lighting-api.js', 'PBR lighting: dir/point/spot lights, materials, tonemap'],
    ['kernel-api.js', "bro.kernel: brokernel CPU/GPU compute kernels and 'kernel' canvas contexts"],
    ['tiles-api.js', 'bro.tiles.createCache: GPU tile caches over a plane or cube-sphere quadtree'],
    ['voxeldag-api.js', 'bro.voxeldag.createWorld: sparse voxel DAG regions raymarched on GPU'],
    ['eye-api.js', 'bro.eye: deterministic visual, DOM, and 3D spatial critic'],
    ['mesh-api.js', 'bro.mesh: Mesh, primitives, CSG, simplification, analysis'],
    ['mesh-bvh-api.js', 'MeshBVH ray / closest-point queries, ProgressiveMesh LOD'],
    ['mesh-io-api.js', 'bro.mesh I/O: loaders/savers, Draco, splats, isosurface, PolyMesh'],
    ['mesh-tetrahedra-api.js', 'bro.mesh.tetrahedra: a closed surface filled with tetrahedra, for finite elements'],
    ['mesh-plants-api.js','bro.mesh procedural: sweeps, leaf cards, branch trees, LSystem'],
    ['rigging-api.js', 'bro.rigging: skins, skeletons, poses, clips, IK, autoRig'],
    ['animation-api.js', 'Keyframe clips, blend spaces, state machine, root motion'],
    ['creature-api.js', 'bro.creature: procedural creatures (gait, planted feet, leg IK, poses, springs), Ground, flesh'],
    ['terrain-api.js', 'Chunked height-field terrain: noise, streaming, edits, raycast'],
    ['tile-api.js', 'scene.createTileWorld: square + hex tile grids'],
    ['flora-api.js', 'bro.flora: ecosystem sim, plants, foliage, blooms'],
    ['gizmo-api.js', '3D transform handles for scene editing'],
  ]],
  ['Physics & audio', [
    ['dynamics-api.js', 'bro.dynamics: rigid bodies over Box3D, joints, touches and hits, raycasts'],
    ['dynamics-bridges-api.js', 'bro.dynamics bridges: @cpu kernel fields (plane/sphere/sdf), bulk instance tables, batch raycasts, scene/kernel sync'],
    ['dynamics-water-api.js', 'bro.dynamics water: what floats and how it moves by its shape, boats, waves, currents'],
    ['audio-api.js', 'AudioContext, Web Audio nodes, synth, sequencing, spatial'],
    ['audio-engine-api.js', 'AudioContext engine API: id-addressed voices, clips, buses, effects'],
    ['audio-synth-graph-api.js', 'SynthGraph: procedural sound voices from declarative graphs'],
    ['audio-world-api.js', 'bro.audio: physical materials, emitters, AV-sync timeline, GPU streams, world acoustics, replay'],
    ['audio-output-api.js', "bro.audio.output: the listener's output stage, what an app lets apply, meters, spectra, curve responses"],
    ['score-api.js', 'bro.score: written music, MusicXML, MIDI, ABC, theory, performance, instruments, sheet music'],
    ['ear-api.js', 'bro.ear: offline audio analysis, spectrograms, comparison, fitting'],
    ['mic-api.js', 'bro.mic: live mic chunk consumer'],
    ['loopback-api.js', "bro.loopback: what the machine plays (system mix or one app's audio) as live chunks"],
  ]],
  ['On-device AI/ML', [
    ['gpu-api.js', 'bro.gpu: runtime backend probe (vulkan / cuda / metal / cpu)'],
    ['models-api.js', 'bro.models: model weights discovery and verified resumable downloads'],
    ['tensor-api.js', 'bro.tensor: GpuTensor, RNG, safetensors, dense ops, optimisers'],
    ['tensor-nn-api.js', 'bro.tensor part 2: attention, conv, quant, audio/codec ops'],
    ['tensor-tape-api.js', 'bro.tensor.createTape: unified reverse-mode autodiff tape, diff render/physics/critics/layout, and zero-copy tensor/engine buffers'],
    ['ad-api.js', 'bro.ad: native JIT-compiled differentiable JavaScript via Brass MIR AD (grad, jvp, vjp, hvp, SMT verify)'],
    ['prob-api.js', 'bro.prob: differentiable probabilistic inference (HMC, VI), iLQR optimal control, and constrained runtime auto-tuning'],
    ['lm-api.js', 'bro.lm: Qwen3 / Mistral text generation'],
    ['lm-reflex-api.js', 'bro.lm.loadReflex / loadReflexTrainer: sub-millisecond sliver reflex models, batched scoring, and online DAgger training'],
    ['laya-api.js', 'bro.lm.loadLaya: Laya neural decision model & multi-GPU scheduler'],
    ['diffusion-api.js', 'bro.diffusion: text-to-image (U-Net/VAE/LoRA)'],
    ['diffusion-control-api.js', 'bro.diffusion steering: ControlNet, control vectors, krea2, VAE'],
    ['tts-api.js', 'bro.tts: text-to-speech (Kokoro, Qwen3-TTS, OmniVoice)'],
    ['stt-api.js', 'bro.stt: Whisper, Parakeet-TDT, Qwen3-ASR'],
    ['diar-api.js', 'bro.diar: speaker diarization (streaming + clustering)'],
    ['motion-api.js', 'bro.motion: text-to-motion (G1 skeleton)'],
    ['wake-api.js', 'bro.wake: streaming wake-word detection'],
    ['kws-api.js', 'bro.kws: open-vocabulary keyword spotting'],
    ['sense-api.js', 'bro.sense: model-free acoustic sensors (VAD/onset)'],
    ['gesture-api.js', 'bro.gesture: non-speech gesture matching'],
    ['listen-api.js', 'bro.listen: N concurrent unmixed audio streams'],
    ['vision-api.js', 'bro.vision: SAM, SAM 2.1, depth, normals, matting, ControlNet, wildlife'],
    ['triposplat-api.js', 'bro.triposplat: single image to a 3D Gaussian splat'],
    ['rave-api.js', 'bro.rave: RAVE neural audio autoencoder'],
    ['music-api.js', 'bro.music: YuE2-3B song generation, stage seams, and YuE2 VAE'],
    ['music-separate-api.js', 'bro.music.loadSeparator: HTDemucs 4-stem source separation'],
    ['music-endless-api.js', 'yue.endless: steered endless instrumental YuE2 stream and beat phase'],
  ]],
  ['Game & networking', [
    ['ai-api.js', 'bro.ai: index of the game-AI surface, split by area'],
    ['ai-game-api.js', 'bro.ai.game: NavGrid, HexNav, NavMesh, pathfinding'],
    ['ai-game-planning.js', 'bro.ai.game: Agent, World, Unit, steering, perception'],
    ['ai-game-learning.js', 'bro.ai.game: MCTS family, planners, belief, replay'],
    ['ai-nn-api.js', 'bro.ai.game.nn: circuits, nets, ops, WeightsHandle'],
    ['ai-learn-api.js', 'bro.ai.game.learn: replay buffers, trainers, inference'],
    ['ai-game-tools.js', 'bro.ai.game.grid: observation windows, tapes, GridTrainer'],
    ['net-api.js', 'bro.net: game networking over UDP'],
    ['net-sync-api.js', 'bro.net.sync: replication + RPCs (host-star)'],
  ]],
  ['Native shell & tools', [
    ['dialogs-api.js', 'Native open/save file and folder dialogs'],
    ['menu-api.js', 'bro.menu: native menu bar'],
    ['math-api.js', 'bro.math: bromath types (SpatialHash3D)'],
    ['paths-api.js', 'bro.appDir / bro.resolvePath: real filesystem paths'],
    ['app-api.js', 'bro.app: folder app identity, argv, config/data/cache dirs, permissions, reload'],
    ['permissions-api.js', 'bro.permissions: capability grants, queries, and dev-mode store'],
    ['terminal-api.js', '<terminal> + bro.terminal: native terminal element over bropty'],
    ['cas-api.js', 'bro.cas: BLAKE3, FastCDC chunking, Merkle DAG store, GC, and resumable delta sync'],
    ['table-api.js', 'bro.table: off-heap columnar store, zero-copy views, and JIT query engine'],
    ['zip-api.js', 'bro.zip: zip, tar and gzip archives, read and written, whole or in pieces'],
    ['sheet-api.js', 'bro.sheet: Excel workbooks (xlsx) and CSV: cells, styles, formulas calculated, charts, tables'],
    ['sheet-data-api.js', 'bro.sheet: pivot tables, chart values, conditional formats, validation, explaining and checking formulas'],
    ['sheet-edit-api.js', 'bro.sheet: rows and columns put in and taken out, charts moved, undo by mark and rewind, evaluating a formula, conditional formats as drawn'],
    ['office-formats-api.js','ods, xls, odt, rtf, epub, doc, eml, msg, Markdown, odp and ppt through bro.sheet, bro.doc and bro.slides; documents to PDF'],
    ['doc-api.js', 'bro.doc: Word documents (docx), from and to blocks and HTML'],
    ['calendar-api.js', 'bro.calendar: calendars, invitations and contacts (ics, vcf) opened and saved, and what takes place between two dates'],
    ['slides-api.js', 'bro.slides: PowerPoint presentations (pptx): text, pictures, shapes, tables, charts, notes, builds, transitions, templates'],
    ['geo-api.js', 'bro.geo: maps and places: map files, geometry, projections, labels, tilesets, a map view'],
    ['geo-raster-api.js', 'bro.geo rasters: elevation and satellite GeoTIFF, warp, map algebra, hillshade, viewshed, watersheds, terrain meshes'],
    ['geo-net-api.js', 'bro.geo networks: OpenStreetMap, routes, travel times, isochrones, matching GPS tracks, delivery rounds, NMEA'],
    ['geo-map-api.js', 'bro.geo.map: a finished map to canvas, SVG and PDF; buffers and polygons on the whole globe, dated datums, tileset writing'],
    ['geo-mesh-api.js', 'bro.geo.triangulate: triangles between given edges, and meshes of good ones (Ruppert)'],
    ['linalg-api.js', 'bro.linalg: matrices in double precision, dense and sparse: solving, least squares, eigenvalues, SVD, iterative solvers'],
    ['cad-api.js','bro.cad: exact solids and sketches for real parts: features, measures, checks, drawings, STEP, STL, 3MF, DXF, slicing'],
    ['solve-api.js','bro.solve / bro.prove / bro.fuzz: int32 SMT solver and static verification'],
    ['verify-api.js', 'bro.verify: autonomous MCTS perceptual (eye/ear/themes/a11y) and formal SMT app verifier'],
    ['profiler-api.js', 'bro.profiler: where the time goes (functions, lines, call paths, frame parts, GPU), profiles compared, heap snapshots'],
    ['inbox-api.js', 'bro.inbox: agent inbox service and request/response registration'],
    ['ctl-api.js', 'bro.ctl: persistent pipelined agent-control IPC, structured JSON @view, and push watch'],
    ['steam-api.js', 'bro.steam: Steamworks integration (identity, overlay, lobbies, voice)'],
  ]],
  ['Desktop substrate', [
    ['search-api.js', 'bro.search: fuzzy matching, directory walk, and regex grep'],
    ['themes-api.js', 'bro.themes: color schemes, WCAG/APCA contrast, import/export'],
    ['displays-api.js', 'bro.displays: display snapshot, test-then-revert config, night light'],
    ['seat-api.js', 'bro.seat: session state, VT switching, lock events, idle inhibition'],
    ['compositor-api.js', 'bro.compositor: window management, workspace switching, layouts'],
    ['wl-api.js', 'bro.wl: Wayland client protocols (layer-shell, toplevel, lock, screencopy)'],
    ['a11y-api.js', 'bro.a11y: accessibility tree inspection, announcements, custom roles'],
    ['remote-api.js', 'bro.remote: host this screen for a remote viewer; <remoteview> sessions'],
    ['apps-api.js', 'bro.apps: desktop application discovery, MIME defaults, and launch (helm)'],
    ['clip-api.js', 'bro.clip: system clipboard history and MIME selection daemon (helm)'],
    ['conf-api.js', 'bro.conf: hierarchical desktop settings store and change watches (helm)'],
    ['cred-api.js', 'bro.cred: OS keyring and credential storage (helm)'],
    ['decor-api.js', 'bro.decor: window frame decorations and hit regions (helm)'],
    ['ime-api.js', 'bro.ime: input-method framework bridge and preedit state (helm)'],
    ['keys-api.js', 'bro.keys: global keybinding grabs and shortcut registration (helm)'],
    ['mpris-api.js', 'bro.mpris: MPRIS media player controls and now-playing metadata (helm)'],
    ['portal-api.js', 'bro.portal: XDG desktop portal dialogs, URIs, and screencast requests (helm)'],
    ['pulse-api.js', 'bro.pulse: PulseAudio / PipeWire volume, sink/source, and per-app streams (helm)'],
    ['sys-api.js', 'bro.sys: system audio, network, Bluetooth, power, and notifications (helm)'],
    ['thumb-api.js', 'bro.thumb: asynchronous freedesktop file thumbnail generation (helm)'],
    ['vfs-api.js', 'bro.vfs: desktop virtual filesystem, mounts, trash, and file ops (helm)'],
  ]],
];

function extractMdSummary(path) {
  let heading = '';
  for (const line of Bronze.fs.readText(path).split(/\r?\n/)) {
    const s = line.trim();
    if (!s) continue;
    if (s.startsWith('#')) {
      if (!heading) heading = s.replace(/^#+/, '').trim();
      continue;
    }
    if (/^(?:```|\||-|\*|>)/.test(s)) continue;
    return s.replace(/\[([^\]]+)\]\([^)]+\)/g, '$1').slice(0, 140);
  }
  return heading || Bronze.path.stem(path);
}

function extractJsSummary(path) {
  const lines = Bronze.fs.readText(path).split(/\r?\n/).slice(0, 25);
  for (const line of lines) {
    let s = line.trim().replace(/^[/*]+/, '').replace(/[*/]+$/, '').trim();
    if (s.startsWith('@fileoverview')) {
      s = s.slice('@fileoverview'.length).trim();
    }
    if (!s || /^[=\-* ]+$/.test(s) || s.startsWith('@')) continue;
    return s.slice(0, 140);
  }
  return Bronze.path.stem(path);
}

function listDocsByExt(ext) {
  return new Set(Bronze.fs.listDir(DOCS_DIR).filter((name) => name.endsWith(ext)));
}

function buildGuides() {
  const onDisk = listDocsByExt('.md');
  const guides = [];
  const seen = new Set();
  for (const [fname, desc] of GUIDE_ORDER) {
    if (onDisk.has(fname)) {
      guides.push({ file: fname, desc });
      seen.add(fname);
    }
  }
  for (const fname of [...onDisk].filter((f) => !seen.has(f)).sort(lexCmp)) {
    guides.push({ file: fname, desc: extractMdSummary(Bronze.path.join(DOCS_DIR, fname)) });
  }
  return guides;
}

function buildApiGroups() {
  const onDisk = listDocsByExt('.js');
  const groups = [];
  const seen = new Set();
  for (const [heading, items] of API_GROUPS) {
    const entries = [];
    for (const [fname, desc] of items) {
      if (onDisk.has(fname)) {
        entries.push({ file: fname, desc });
        seen.add(fname);
      }
    }
    if (entries.length) groups.push({ heading, items: entries });
  }
  const extra = [...onDisk].filter((f) => !seen.has(f)).sort(lexCmp);
  if (extra.length) {
    groups.push({
      heading: 'Other APIs',
      items: extra.map((f) => ({ file: f, desc: extractJsSummary(Bronze.path.join(DOCS_DIR, f)) })),
    });
  }
  return groups;
}

function buildSkeletons() {
  const out = [];
  if (!Bronze.fs.isDir(SKELETONS_DIR)) return out;
  for (const name of Bronze.fs.listDir(SKELETONS_DIR).sort(lexCmp)) {
    const d = Bronze.path.join(SKELETONS_DIR, name);
    if (!Bronze.fs.isDir(d)) continue;
    const manifest = Bronze.path.join(d, 'bro.json');
    const hasManifest = Bronze.fs.exists(manifest);
    if (!hasManifest && !Bronze.fs.exists(Bronze.path.join(d, 'index.html'))) continue;
    let title = name;
    let desc = '';
    if (hasManifest) {
      const data = JSON.parse(Bronze.fs.readText(manifest));
      title = data.title || data.name || name;
      desc = data.description || title;
    }
    out.push({ name, title, description: desc });
  }
  return out;
}

function parseEcosystemRoles() {
  const roles = new Map();
  if (!Bronze.fs.exists(ECOSYSTEM_MD)) return roles;
  const rowRe = /^\|\s*\[([^\]]+)\]\([^)]+\)\s*\|\s*([^|]+?)\s*\|/;
  for (const line of Bronze.fs.readText(ECOSYSTEM_MD).split(/\r?\n/)) {
    const m = rowRe.exec(line.trim());
    if (m) {
      const name = m[1].trim();
      const role = m[2].trim().replace(/\[([^\]]+)\]\([^)]+\)/g, '$1');
      roles.set(name, role);
    }
  }
  return roles;
}

function buildRepos() {
  const roles = parseEcosystemRoles();
  const repos = [];
  if (!Bronze.fs.exists(REPOS_TXT)) return repos;
  for (const line of Bronze.fs.readText(REPOS_TXT).split(/\r?\n/)) {
    const s = line.trim();
    if (!s || s.startsWith('#')) continue;
    const parts = s.split(/\s+/);
    if (parts.length < 5) continue;
    const [name, group, , , platforms] = parts;
    repos.push({
      name,
      group,
      platforms,
      role: roles.get(name) || '',
      url: `https://github.com/wlejon/${name}`,
    });
  }
  return repos;
}

// The lines of the comment a file begins with.
function firstComment(src) {
  const text = src.trimStart();
  if (text.startsWith('/*')) return text.slice(0, text.indexOf('*/')).split('\n');
  const lines = text.split('\n');
  const end = lines.findIndex((l) => !l.startsWith('//'));
  return end < 0 ? lines : lines.slice(0, end);
}

// An API file whose first comment lists its calls, a line each (`bro.eye.fit(renderFn, opts)
// deterministic search ...`, three or more), lists all that it documents: a call left
// out is one that nobody finds. Returns what is missing.
function missingFromIndexes() {
  const out = [];
  for (const file of [...listDocsByExt('.js')].sort(lexCmp)) {
    const src = Bronze.fs.readText(Bronze.path.join(DOCS_DIR, file));
    const head = firstComment(src);
    const listed = new Set();
    for (const line of head) {
      const m = /^\s*(?:\*|\/\/)\s+(bro\.[\w$.]+)\(.*?\)\s+\S/.exec(line);
      if (m) listed.add(m[1]);
    }
    if (listed.size < 3) continue;
    const defined = src.matchAll(/^\s*(bro\.[\w$.]+)\s*=\s*(?:async\s+)?function\b/gm);
    for (const name of new Set([...defined].map((m) => m[1]))) if (!listed.has(name)) out.push({ file, name });
  }
  return out;
}

function setsEqual(a, b) {
  if (a.size !== b.size) return false;
  for (const x of a) if (!b.has(x)) return false;
  return true;
}

function main() {
  const check = Bronze.args.includes('--check');
  const catalog = {
    guides: buildGuides(),
    apiGroups: buildApiGroups(),
    skeletons: buildSkeletons(),
    repos: buildRepos(),
  };
  const rendered = JSON.stringify(catalog, null, 2) + '\n';

  // Sanity-check 100% docs/*.js and docs/*.md coverage.
  const indexedMd = new Set(catalog.guides.map((g) => g.file));
  const indexedJs = new Set(catalog.apiGroups.flatMap((grp) => grp.items.map((it) => it.file)));
  const actualMd = listDocsByExt('.md');
  const actualJs = listDocsByExt('.js');
  if (!setsEqual(indexedMd, actualMd) || !setsEqual(indexedJs, actualJs)) {
    console.error('ERROR: docs coverage mismatch');
    Bronze.exit(1);
  }

  const unlisted = missingFromIndexes();
  if (unlisted.length) {
    for (const { file, name } of unlisted) console.error(`ERROR: docs/${file} documents ${name}, and its index at the top does not list it`);
    Bronze.exit(1);
  }

  const summary = `(${indexedMd.size} guides, ${indexedJs.size} API docs, ${catalog.skeletons.length} skeletons, ${catalog.repos.length} repos)`;
  if (check) {
    if (!Bronze.fs.exists(CATALOG_OUT)) {
      console.error(`ERROR: ${CATALOG_OUT} does not exist. Run: bronze run scripts/gen-docs-catalog.js`);
      Bronze.exit(1);
    }
    if (Bronze.fs.readText(CATALOG_OUT) !== rendered) {
      console.error('ERROR: docs/catalog.json is out of date. Run: bronze run scripts/gen-docs-catalog.js');
      Bronze.exit(1);
    }
    if (!generateBroDts({ root: ROOT, check: true })) {
      Bronze.exit(1);
    }
    console.log(`OK: docs/catalog.json in sync ${summary}`);
    return;
  }

  Bronze.fs.writeText(CATALOG_OUT, rendered);
  console.log(`Wrote ${CATALOG_OUT} ${summary}`);
  generateBroDts({ root: ROOT, check: false });
}

main();
