#!/usr/bin/env python3
"""Generate docs/catalog.json from live docs/, system/skeletons/, scripts/repos.txt,
and docs/ecosystem.md.

Usage:
  python3 scripts/gen-docs-catalog.py          # write docs/catalog.json
  python3 scripts/gen-docs-catalog.py --check  # exit 1 if out of sync or missing files
"""

from __future__ import annotations

import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DOCS_DIR = ROOT / "docs"
SKELETONS_DIR = ROOT / "system" / "skeletons"
REPOS_TXT = ROOT / "scripts" / "repos.txt"
ECOSYSTEM_MD = DOCS_DIR / "ecosystem.md"
CATALOG_OUT = DOCS_DIR / "catalog.json"

GUIDE_ORDER = [
    ("getting-started.md", "Install nightly, run Workshop examples, scaffold and ship your first app"),
    ("apps.md", "Folder apps: manifest, command line, per-app dirs, permissions, install"),
    ("projects.md", "Built-in project manager and starter skeletons"),
    ("hot-reload.md", "Hot reload: edit loop, file watcher, F5 refresh"),
    ("headless.md", "Headless mode: globals, input sim, virtual time, screenshots"),
    ("inspect.md", "DOM inspector, useful in headless and windowed mode"),
    ("agent-control.md", "bro-ctl: local control socket for screenshots, input, eval, recordings"),
    ("agent-view.md", "Agent view: element-handle UI inspection and control via bro-ctl view"),
    ("agent-inbox.md", "Agent inbox: bro-ctl ask / inbox commands across apps or --remote"),
    ("settings.md", "Settings system: defaults, overrides, action binding"),
    ("system-panels.md", "System panels: __bro bridge, panel authoring, PanelLayout"),
    ("screen-capture.md", "Screen capture across platforms and KMS scanout under bro --drm"),
    ("embedding.md", "Linking libbro / bro_engine into your own executable"),
    ("build-options.md", "Build options: platform availability and CMake knobs"),
    ("code-cache.md", "Compiled IL cache: storage format, location, cache keys"),
    ("compile-progress.md", "Compilation progress indicators and styling"),
    ("coverage.md", "OpenCppCoverage line-coverage reports"),
    ("perf-ratchet.md", "Performance regression ratchet and benchmark thresholds"),
    ("ecosystem.md", "Every repo in the bro family: roles, dependencies, platforms"),
    ("multi-repo-workflow.md", "Working across bro and its sibling repos"),
]

# Curated grouping & concise descriptions for API files. Any newly added docs/*.js
# file is still indexed automatically by extracting its top comment summary.
API_GROUPS: list[tuple[str, list[tuple[str, str]]]] = [
    ("Web platform", [
        ("brokit-api.js", "fs, fetch, crypto, WebSocket, streams, storage"),
        ("worker-api.js", "Worker: web worker threads"),
        ("image-api.js", "bro.image: CPU typed-array kernels (decode, geometry, color, preproc)"),
        ("image-gpu-api.js", "bro.image.gpu: brokernel GPU colormap / fbm2D renderer on a 'kernel' canvas"),
        ("imagebitmap-api.js", "ImageBitmap / createImageBitmap"),
        ("file-api.js", "Blob / File, FileReader, URL.createObjectURL"),
        ("clipboard-api.js", "navigator.clipboard, ClipboardItem, and copy/cut/paste events"),
        ("video-api.js", "<video> playback, VideoEncoder (WebM/VP9), GifEncoder"),
        ("media-api.js", "VideoEncoder, GifEncoder, and bro.media (peaks, thumbnails, probe, tags)"),
        ("iframe-api.js", "<iframe src=dir>: isolated sub-document"),
        ("appview-api.js", "<appview src=dir>: inline child app compartment with capability prompts"),
        ("window-api.js", "bro.window: multi-window, borderless, displays"),
        ("matchmedia-api.js", "window.matchMedia: MediaQueryList + change events"),
        ("web-animations-api.js", "element.animate(): WAAPI subset"),
        ("pointer-api.js", "Pointer + Touch Events: capture, compat synthesis"),
        ("gamepad-api.js", "Gamepad API: snapshots, rumble, action bindings"),
        ("time-api.js", "bro.time: global pause + timescale"),
        ("abort-api.js", "AbortController & AbortSignal: cancellation primitives"),
        ("canvas-api.js", "HTMLCanvasElement & CanvasRenderingContext2D"),
        ("webgl2-api.js", "WebGL2RenderingContext: 3D hardware-accelerated graphics"),
        ("custom_elements-api.js", "customElements: custom element registry and lifecycle"),
        ("cssom-api.js", "CSSOM: document.styleSheets, CSSStyleSheet, adoptedStyleSheets, rules"),
        ("domparser-api.js", "DOMParser: XML / HTML string to document tree"),
        ("geometry-api.js", "DOMRect, DOMPoint, DOMMatrix, DOMQuad, and SVG matrix helpers"),
        ("events-api.js", "EventTarget, Event, CustomEvent: DOM event dispatch"),
        ("intl-api.js", "Intl: DateTimeFormat, NumberFormat, Collator"),
        ("text-api.js", "bro.text: text shaping cluster map, caret positioning & UAX #9 bidi diagnostics"),
        ("server-api.js", "bro.server: dedicated server & worker host runtime control"),
    ]),
    ("Graphics & 3D", [
        ("scene-api.js", "3D scene graph: SceneGraph, node core, cameras, render settings"),
        ("scene-nodes-api.js", "Scene node types: meshes, splats, shapes, sprites, particles, decals, probes"),
        ("vegetation-api.js", "Vegetation records and their wind sway (setVegetation)"),
        ("lighting-api.js", "PBR lighting: dir/point/spot lights, materials, tonemap"),
        ("kernel-api.js", "bro.kernel: brokernel CPU/GPU compute kernels and 'kernel' canvas contexts"),
        ("tiles-api.js", "bro.tiles.createCache: GPU tile caches over a plane or cube-sphere quadtree"),
        ("voxeldag-api.js", "bro.voxeldag.createWorld: sparse voxel DAG regions raymarched on GPU"),
        ("eye-api.js", "bro.eye: deterministic visual, DOM, and 3D spatial critic"),
        ("mesh-api.js", "bro.mesh: Mesh, primitives, CSG, simplification, analysis"),
        ("mesh-bvh-api.js", "MeshBVH ray / closest-point queries, ProgressiveMesh LOD"),
        ("mesh-io-api.js", "bro.mesh I/O: loaders/savers, Draco, splats, isosurface, PolyMesh"),
        ("mesh-plants-api.js", "bro.mesh procedural: sweeps, leaf cards, branch trees, LSystem"),
        ("rigging-api.js", "bro.rigging: skins, skeletons, poses, clips, IK, autoRig"),
        ("animation-api.js", "Keyframe clips, blend spaces, state machine, root motion"),
        ("terrain-api.js", "Chunked height-field terrain: noise, streaming, edits, raycast"),
        ("tile-api.js", "scene.createTileWorld: square + hex tile grids"),
        ("flora-api.js", "bro.flora: ecosystem sim, plants, foliage, blooms"),
        ("gizmo-api.js", "3D transform handles for scene editing"),
    ]),
    ("Physics & audio", [
        ("dynamics-api.js", "bro.dynamics: rigid bodies over Box3D, joints, touches and hits, raycasts"),
        ("audio-api.js", "AudioContext, Web Audio nodes, synth, sequencing, spatial"),
        ("audio-engine-api.js", "AudioContext engine API: id-addressed voices, clips, buses, effects"),
        ("audio-synth-graph-api.js", "SynthGraph: procedural sound voices from declarative graphs"),
        ("ear-api.js", "bro.ear: offline audio analysis, spectrograms, comparison, fitting"),
        ("mic-api.js", "bro.mic: live mic chunk consumer"),
    ]),
    ("On-device AI/ML", [
        ("gpu-api.js", "bro.gpu: runtime backend probe (vulkan / cuda / metal / cpu)"),
        ("models-api.js", "bro.models: model weights discovery and verified resumable downloads"),
        ("tensor-api.js", "bro.tensor: GpuTensor, RNG, safetensors, dense ops, optimisers"),
        ("tensor-nn-api.js", "bro.tensor part 2: attention, conv, quant, audio/codec ops"),
        ("lm-api.js", "bro.lm: Qwen3 / Mistral text generation"),
        ("laya-api.js", "bro.lm.loadLaya: Laya neural decision model & multi-GPU scheduler"),
        ("diffusion-api.js", "bro.diffusion: text-to-image (U-Net/VAE/LoRA)"),
        ("diffusion-control-api.js", "bro.diffusion steering: ControlNet, control vectors, krea2, VAE"),
        ("tts-api.js", "bro.tts: text-to-speech (Kokoro, Qwen3-TTS, OmniVoice)"),
        ("stt-api.js", "bro.stt: Whisper, Parakeet-TDT, Qwen3-ASR"),
        ("diar-api.js", "bro.diar: speaker diarization (streaming + clustering)"),
        ("motion-api.js", "bro.motion: text-to-motion (G1 skeleton)"),
        ("wake-api.js", "bro.wake: streaming wake-word detection"),
        ("kws-api.js", "bro.kws: open-vocabulary keyword spotting"),
        ("sense-api.js", "bro.sense: model-free acoustic sensors (VAD/onset)"),
        ("gesture-api.js", "bro.gesture: non-speech gesture matching"),
        ("listen-api.js", "bro.listen: N concurrent unmixed audio streams"),
        ("vision-api.js", "bro.vision: SAM, SAM 2.1, depth, normals, matting, ControlNet, wildlife"),
        ("triposplat-api.js", "bro.triposplat: single image to a 3D Gaussian splat"),
        ("rave-api.js", "bro.rave: RAVE neural audio autoencoder"),
        ("music-api.js", "bro.music: YuE2-3B song generation, stage seams, and YuE2 VAE"),
        ("music-separate-api.js", "bro.music.loadSeparator: HTDemucs 4-stem source separation"),
        ("music-endless-api.js", "yue.endless: steered endless instrumental YuE2 stream and beat phase"),
    ]),
    ("Game & networking", [
        ("ai-api.js", "bro.ai: index of the game-AI surface, split by area"),
        ("ai-game-api.js", "bro.ai.game: NavGrid, HexNav, NavMesh, pathfinding"),
        ("ai-game-planning.js", "bro.ai.game: Agent, World, Unit, steering, perception"),
        ("ai-game-learning.js", "bro.ai.game: MCTS family, planners, belief, replay"),
        ("ai-nn-api.js", "bro.ai.game.nn: circuits, nets, ops, WeightsHandle"),
        ("ai-learn-api.js", "bro.ai.game.learn: replay buffers, trainers, inference"),
        ("ai-game-tools.js", "bro.ai.game.grid: observation windows, tapes, GridTrainer"),
        ("net-api.js", "bro.net: game networking via GNS"),
        ("net-sync-api.js", "bro.net.sync: replication + RPCs (host-star)"),
    ]),
    ("Native shell & tools", [
        ("dialogs-api.js", "Native open/save file and folder dialogs"),
        ("menu-api.js", "bro.menu: native menu bar"),
        ("math-api.js", "bro.math: bromath types (SpatialHash3D)"),
        ("paths-api.js", "bro.appDir / bro.resolvePath: real filesystem paths"),
        ("app-api.js", "bro.app: folder app identity, argv, config/data/cache dirs, permissions, reload"),
        ("permissions-api.js", "bro.permissions: capability grants, queries, and dev-mode store"),
        ("terminal-api.js", "<terminal> + bro.terminal: native terminal element over bropty"),
        ("table-api.js", "bro.table: off-heap columnar store, zero-copy views, and JIT query engine"),
        ("solve-api.js", "bro.solve / bro.prove / bro.fuzz: int32 SMT solver and static verification"),
        ("profiler-api.js", "bro.profiler: bronze sampling profiler (self/total, call graphs)"),
        ("inbox-api.js", "bro.inbox: agent inbox service and request/response registration"),
        ("steam-api.js", "bro.steam: Steamworks integration (identity, overlay, lobbies, voice)"),
    ]),
    ("Desktop substrate", [
        ("search-api.js", "bro.search: fuzzy matching, directory walk, and regex grep"),
        ("themes-api.js", "bro.themes: color schemes, WCAG/APCA contrast, import/export"),
        ("displays-api.js", "bro.displays: display snapshot, test-then-revert config, night light"),
        ("seat-api.js", "bro.seat: session state, VT switching, lock events, idle inhibition"),
        ("compositor-api.js", "bro.compositor: window management, workspace switching, layouts"),
        ("wl-api.js", "bro.wl: Wayland client protocols (layer-shell, toplevel, lock, screencopy)"),
        ("a11y-api.js", "bro.a11y: accessibility tree inspection, announcements, custom roles"),
        ("remote-api.js", "bro.remote: host this screen for a remote viewer; <remoteview> sessions"),
        ("apps-api.js", "bro.apps: desktop application discovery, MIME defaults, and launch (helm)"),
        ("clip-api.js", "bro.clip: system clipboard history and MIME selection daemon (helm)"),
        ("conf-api.js", "bro.conf: hierarchical desktop settings store and change watches (helm)"),
        ("cred-api.js", "bro.cred: OS keyring and credential storage (helm)"),
        ("decor-api.js", "bro.decor: window frame decorations and hit regions (helm)"),
        ("ime-api.js", "bro.ime: input-method framework bridge and preedit state (helm)"),
        ("keys-api.js", "bro.keys: global keybinding grabs and shortcut registration (helm)"),
        ("mpris-api.js", "bro.mpris: MPRIS media player controls and now-playing metadata (helm)"),
        ("portal-api.js", "bro.portal: XDG desktop portal dialogs, URIs, and screencast requests (helm)"),
        ("pulse-api.js", "bro.pulse: PulseAudio / PipeWire volume, sink/source, and per-app streams (helm)"),
        ("sys-api.js", "bro.sys: system audio, network, Bluetooth, power, and notifications (helm)"),
        ("thumb-api.js", "bro.thumb: asynchronous freedesktop file thumbnail generation (helm)"),
        ("vfs-api.js", "bro.vfs: desktop virtual filesystem, mounts, trash, and file ops (helm)"),
    ]),
]


def extract_md_summary(path: pathlib.Path) -> str:
    text = path.read_text(encoding="utf-8", errors="replace")
    heading = ""
    for line in text.splitlines():
        s = line.strip()
        if not s:
            continue
        if s.startswith("#"):
            if not heading:
                heading = s.lstrip("#").strip()
            continue
        if s.startswith(("```", "|", "-", "*", ">")):
            continue
        return re.sub(r"\[([^\]]+)\]\([^)]+\)", r"\1", s)[:140]
    return heading or path.stem


def extract_js_summary(path: pathlib.Path) -> str:
    text = path.read_text(encoding="utf-8", errors="replace")
    for line in text.splitlines()[:25]:
        s = line.strip().lstrip("/*").rstrip("*/").strip()
        if not s or set(s) <= {"=", "-", "*", " "} or s.startswith("@"):
            continue
        return s[:140]
    return path.stem


def build_guides() -> list[dict[str, str]]:
    on_disk = {p.name for p in DOCS_DIR.glob("*.md")}
    guides: list[dict[str, str]] = []
    seen: set[str] = set()
    for fname, desc in GUIDE_ORDER:
        if fname in on_disk:
            guides.append({"file": fname, "desc": desc})
            seen.add(fname)
    for fname in sorted(on_disk - seen):
        guides.append({"file": fname, "desc": extract_md_summary(DOCS_DIR / fname)})
    return guides


def build_api_groups() -> list[dict]:
    on_disk = {p.name for p in DOCS_DIR.glob("*.js")}
    groups: list[dict] = []
    seen: set[str] = set()
    for heading, items in API_GROUPS:
        entries = []
        for fname, desc in items:
            if fname in on_disk:
                entries.append({"file": fname, "desc": desc})
                seen.add(fname)
        if entries:
            groups.append({"heading": heading, "items": entries})
    extra = sorted(on_disk - seen)
    if extra:
        extra_entries = [{"file": f, "desc": extract_js_summary(DOCS_DIR / f)} for f in extra]
        groups.append({"heading": "Other APIs", "items": extra_entries})
    return groups


def build_skeletons() -> list[dict[str, str]]:
    out: list[dict[str, str]] = []
    if not SKELETONS_DIR.is_dir():
        return out
    for d in sorted(SKELETONS_DIR.iterdir(), key=lambda p: p.name):
        if not d.is_dir():
            continue
        manifest = d / "bro.json"
        if not manifest.exists() and not (d / "index.html").exists():
            continue
        title = d.name
        desc = ""
        if manifest.exists():
            data = json.loads(manifest.read_text(encoding="utf-8"))
            title = data.get("title") or data.get("name") or d.name
            desc = data.get("description") or title
        out.append({"name": d.name, "title": title, "description": desc})
    return out


def parse_ecosystem_roles() -> dict[str, str]:
    roles: dict[str, str] = {}
    if not ECOSYSTEM_MD.exists():
        return roles
    row_re = re.compile(r"^\|\s*\[([^\]]+)\]\([^)]+\)\s*\|\s*([^|]+?)\s*\|")
    for line in ECOSYSTEM_MD.read_text(encoding="utf-8").splitlines():
        m = row_re.match(line.strip())
        if m:
            name = m.group(1).strip()
            role = re.sub(r"\[([^\]]+)\]\([^)]+\)", r"\1", m.group(2).strip())
            roles[name] = role
    return roles


def build_repos() -> list[dict[str, str]]:
    roles = parse_ecosystem_roles()
    repos: list[dict[str, str]] = []
    if not REPOS_TXT.exists():
        return repos
    for line in REPOS_TXT.read_text(encoding="utf-8").splitlines():
        s = line.strip()
        if not s or s.startswith("#"):
            continue
        parts = s.split()
        if len(parts) < 5:
            continue
        name, group, _bro, _gh, platforms = parts[:5]
        repos.append({
            "name": name,
            "group": group,
            "platforms": platforms,
            "role": roles.get(name, ""),
            "url": f"https://github.com/wlejon/{name}",
        })
    return repos


def generate_catalog() -> dict:
    return {
        "guides": build_guides(),
        "apiGroups": build_api_groups(),
        "skeletons": build_skeletons(),
        "repos": build_repos(),
    }


def main() -> int:
    check = "--check" in sys.argv[1:]
    catalog = generate_catalog()
    rendered = json.dumps(catalog, indent=2, ensure_ascii=False) + "\n"

    # Sanity-check 100% docs/*.js and docs/*.md coverage.
    indexed_md = {g["file"] for g in catalog["guides"]}
    indexed_js = {item["file"] for grp in catalog["apiGroups"] for item in grp["items"]}
    actual_md = {p.name for p in DOCS_DIR.glob("*.md")}
    actual_js = {p.name for p in DOCS_DIR.glob("*.js")}
    if indexed_md != actual_md or indexed_js != actual_js:
        print("ERROR: docs coverage mismatch", file=sys.stderr)
        return 1

    if check:
        if not CATALOG_OUT.exists():
            print(f"ERROR: {CATALOG_OUT} does not exist. Run: python3 scripts/gen-docs-catalog.py", file=sys.stderr)
            return 1
        current = CATALOG_OUT.read_text(encoding="utf-8")
        if current != rendered:
            print("ERROR: docs/catalog.json is out of date. Run: python3 scripts/gen-docs-catalog.py", file=sys.stderr)
            return 1
        print(
            f"OK: docs/catalog.json in sync "
            f"({len(indexed_md)} guides, {len(indexed_js)} API docs, "
            f"{len(catalog['skeletons'])} skeletons, {len(catalog['repos'])} repos)"
        )
        return 0

    CATALOG_OUT.write_text(rendered, encoding="utf-8")
    print(
        f"Wrote {CATALOG_OUT} "
        f"({len(indexed_md)} guides, {len(indexed_js)} API docs, "
        f"{len(catalog['skeletons'])} skeletons, {len(catalog['repos'])} repos)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
