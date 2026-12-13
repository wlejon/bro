# Getting Started with bro

`bro` runs desktop apps and games written in plain HTML, CSS, and JavaScript inside one native C++20 process (custom layout engine, Skia, Vulkan 1.3, Box3D physics, real-time audio, and on-device GPU AI).

`bro` is pre-alpha and moves quickly — the recommended channel is the automated **nightly** build, which packages the runtime, starter templates, `workshop/` examples, and offline API `docs/` together every night.

---

## 1. Install the nightly build

### Linux (x64) & macOS (Apple Silicon)

```sh
curl -fsSL https://wlejon.github.io/bro/install.sh | sh
```

Or download the zip directly:
- Linux x64: [`bro-linux-x64.zip`](https://github.com/wlejon/bro/releases/latest/download/bro-linux-x64.zip)
- macOS arm64: [`bro-macos-arm64.zip`](https://github.com/wlejon/bro/releases/latest/download/bro-macos-arm64.zip)

> **macOS note:** Nightly zips are ad-hoc signed, not notarized. `install.sh` clears the quarantine attribute automatically. If you unzipped manually and Gatekeeper blocks `Bro.app`, run `xattr -dr com.apple.quarantine Bro.app` or right-click `Bro.app` → **Open**.

### Windows (x64)

```powershell
irm https://wlejon.github.io/bro/install.ps1 | iex
```

Or download [`bro-win-x64.zip`](https://github.com/wlejon/bro/releases/latest/download/bro-win-x64.zip) (Authenticode-signed) and unzip it anywhere.

### What's inside the single download

| Path | What it is |
|---|---|
| `bro` / `Bro.app` | Windowed runtime (opens the Project Manager with no arguments) |
| `bro-headless` | Full-pipeline headless runner for scripting, screenshots, and tests |
| `bro-ctl` | Local control CLI for inspecting and driving a live `bro` window |
| `bro-server` | Headless dedicated game server |
| `workshop/` | Runnable games, 3D worlds, synth/shader tools, and local AI labs |
| `docs/` | Complete annotated `*-api.js` references and guides matched to this build |
| `AGENTS.md` | Quick-reference instructions for coding agents working in this folder |

---

## 2. Try working examples first

Launch the Project Manager with no arguments:

```sh
bro
```

Or open the bundled **Bro Workshop** launcher or jump straight into a showcase world:

```sh
bro workshop                        # open the app launcher
bro workshop/demos/creek            # mountain stream, mist, deer & HRTF birdsong
bro workshop/demos/shore            # coastal cove, breaking surf & seabirds
bro workshop/demos/halt             # rainy night railway halt, puddles & railcar
bro workshop/demos/clockroom        # procedural Vulkan RT-GI clockmaker's room
```

(If you used `install.sh`, `workshop/` lives under `~/.local/share/bro/nightly/workshop`; on Windows, `%LOCALAPPDATA%\Programs\bro\workshop`.)

---

## 3. Create your first app

Scaffold a starter folder from the terminal:

```sh
bro --list-templates
bro --init my-app
bro my-app
```

Or pick a starting template (`blank`, `canvas2d`, `physics`, `scene3d`, `ai`, `headless-tool`):

```sh
bro --init my-3d-app --template scene3d
bro my-3d-app
```

### Anatomy of a `bro` app

An app is just a directory containing `index.html` and an optional `bro.json`:

```text
my-app/
  bro.json        # window size, title, hot-reload, capabilities
  index.html      # entry page
  style.css       # standard CSS (flexbox, grid, variables, etc.)
  app.js          # runs natively via Bronze + Brass JIT
```

Example `bro.json`:

```json
{
  "name": "My App",
  "width": 960,
  "height": 640
}
```

Folder apps hot-reload automatically on file save in windowed `bro` (you can also press `F5`, or set `"watch": false` to disable watching). See [hot-reload.md](hot-reload.md) and [apps.md](apps.md) for all manifest fields and capability permissions.

---

## 4. Building with a coding agent

`bro` is designed for closed-loop agent engineering — coding agents (Claude Code, Antigravity, Cursor, Codex, etc.) can build, measure, see, hear, and verify native apps deterministically:

1. **Read local API docs, not guesses:** Every nightly download ships `./docs/` (`*-api.js` JSDoc files + `catalog.json`) and `./AGENTS.md` matching that exact binary. Point your agent at `./docs/` so it reads exact signatures for `bro.scene`, `bro.dynamics`, `bro.lm`, `AudioContext`, etc.
2. **Measure visuals, DOM, and 3D geometry with `bro.eye`:** Instead of relying only on raw screenshots, `bro.eye` ([eye-api.js](eye-api.js)) provides deterministic pixel-grounded DOM audits (`audit` — WCAG/APCA contrast, truncation, overlap, clip), 3D scene/BVH/geometry audits (`scene`, `structure`, `clearance`, `conformance`, `diagnose`, `lookdev`, `closeup`), temporal motion stability (`motion`), unified 4D radiometry/reflection/AV-sync checks (`world`), diagnostic contact sheets (`visualize`), and CMA-ES parameter fitting (`fit`).
3. **Measure and fit audio with `bro.ear`:** `bro.ear` ([ear-api.js](ear-api.js)) analyzes rendered audio deterministically (`measure`, `transcribe`, `compare`, `loudness`, `spectrogram`, `cochleagram`, and SynthGraph parameter `fit`) without needing an audio device.
4. **Test deterministically without a window:** Run `bro-headless` with virtual time, screenshots, and audio capture:
   ```sh
   bro-headless my-app -e "advanceTime(250); console.log(JSON.stringify(bro.eye.audit())); screenshot('out.png')"
   ```
   See [headless.md](headless.md) for all headless helpers.
5. **Inspect and drive live windows:** `bro-ctl` connects to a running `bro` window with a compact, revision-diffed text view (`view --since=rN`), handle-based input, screenshots, and JS eval. See [agent-control.md](agent-control.md) and [agent-view.md](agent-view.md).

---

## 5. Package as a standalone native app

When your app is ready to use like any other desktop program:

```sh
bro --install my-app
```

`--install` copies the app into your user apps directory, stamps a small native executable named after your app, ahead-of-time compiles its JavaScript via Brass (no C++ compiler or linker required on your machine), and registers a desktop launcher / Start Menu shortcut.

To stamp a standalone executable at a custom path without installing:

```sh
bro --build-exe my-app --out ./my-app-bin
```

See [apps.md](apps.md) for details on app IDs, per-app config/data/cache directories, permissions, and `--uninstall`.

---

## 6. Building `bro` from source

If you want to hack on the C++20 engine or sibling libraries (`bronze`, `brass`, `htmlayout`, `brotensor`, etc.):

```sh
git clone https://github.com/wlejon/bro
cd bro
cmake -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-release
```

Skia downloads automatically (prebuilt, SHA-256 verified) and sibling libraries resolve from `../<repo>` when present or fetch `main` at configure time. See [BUILDING.md](https://github.com/wlejon/bro/blob/main/BUILDING.md) and [ecosystem.md](ecosystem.md).
