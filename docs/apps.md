# Folder apps: the manifest, the runtime, installing

A folder holding a `bro.json` and an `index.html` is a desktop application.
The stock `bro` runs it (`bro <dir> [args...]`), and the folder carries no
native code, no build and no pins. When an app needs something native, that
capability goes into bro (or into a sibling library exposed as `bro.<x>`),
never into the app. The engine compiles its scripts: in process for a
folder, and ahead of time, on what its first run did, for an installed app
("Ahead-of-time scripts").

Each app runs as its own bro process. An installed app's process is named for
the app (`helm-calculator`), started by its own small executable, and every
bro process maps the one engine library, libbro ([The app's
executable](#the-apps-executable)). On Linux under helm it is an ordinary
Wayland client of the compositor.

This page covers the manifest keys that make a folder an application. The
window keys (`title`, `width`, `height`, `minWidth`, `resizable`, `splash`,
`watch`, ...) are listed by `bro --help`; project manifests (`default_app`,
`lib`, `system`) are in [projects.md](projects.md). What the running app sees
is [app-api.js](app-api.js) (`bro.app`).

## The manifest

```json
{
    "id": "org.example.Notes",
    "name": "Notes",
    "version": "1.4.0",
    "description": "Plain-text notes",
    "icon": "assets/icon.png",
    "categories": ["Utility", "TextEditor"],
    "keywords": ["text", "notes"],
    "singleInstance": true,
    "fileTypes": [
        { "name": "Text", "mimeTypes": ["text/plain", "text/markdown"], "extensions": ["txt", "md"] }
    ],
    "actions": [
        { "id": "new-window", "name": "New Window", "args": ["--new-window"] }
    ],
    "permissions": [],

    "width": 900, "height": 640, "minWidth": 360, "minHeight": 240,
    "splash": false, "watch": false
}
```

| Key | Meaning |
|---|---|
| `id` | Reverse-DNS (`org.example.Notes`) or a slug (`notes`): `[A-Za-z0-9._-]`, no leading/trailing `.`, no `..`. It becomes the window's Wayland `app_id` / Windows AppUserModelID, the desktop entry's name (`<id>.desktop`), the single-instance channel and the key of the app's directories. Without one, the folder's name is the id, `bro.log` is written in the working directory, and settings live beside the executable. |
| `name`, `version`, `description` | Shown by launchers (desktop entry `Name`, `Comment`). `name` is also the window's title until the page has one (below). |
| `icon` | Path relative to the app folder: an SVG or any bitmap bro decodes. It is the window icon (title bar and taskbar on Windows, `xdg-toplevel-icon` where a Wayland compositor offers it), and the desktop entry names its absolute path, which is how a Wayland shell finds it through the window's `app_id`. |
| `categories`, `keywords` | FreeDesktop menu categories and search keywords. |
| `singleInstance` | A launch while the app runs hands its argv and working directory to the running instance and exits (below). |
| `display` | `false` hides the app from launchers (`NoDisplay=true`): a helper started by another app. |
| `fileTypes` | What the app opens: the desktop entry's `MimeType=`, and `%F` in its `Exec=` so the opened files arrive as arguments. |
| `actions` | Launcher actions: `[Desktop Action <id>]` entries that run the app with `args`. `id` is `[A-Za-z0-9-]`. |
| `permissions` | The capabilities the app may ask for (below). Declaring one grants nothing. |
| `audioOutput` | Which parts of the listener's audio output settings apply in this app: `true` (all, the default), `false`/`"exact"` (only headphone correction and hearing compensation), `"none"`, or an object of parts (`{"dynamics": false}`). See [settings.md](settings.md#audio-output). |
| `packs` | Optional runtime capability pack allowlist (e.g. `["soundml", "lm"]` or `[]` for core only; known packs: `flora`, `lm`, `soundml`, `vision`, `diffusion`, `net`, `remote`, `wl`). Omitted enables all installed packs; prerequisites expand automatically (`soundml` → `lm`, `diffusion` → `lm`, `vision`). Disabled packs expose `{ available: false }` stubs and are never `dlopen`ed. |
| `mounts` | More virtual path prefixes, like `/lib`: `{"tats": "../../../tats"}` mounts that folder (relative to the app's; an absolute path is ignored with a warning) at `/tats`, so `import('/tats/js/x.js')`, `fetch` and `fs` reach it. A name is `[A-Za-z0-9_-]` and not `lib`, `system`, `std` or `app`; a folder that is not there is skipped with a warning (an import from it then fails, which the app can catch). `--install` does not copy a mounted folder. One in the user's home that is neither in the app's project nor beside the app is read only with the `files` permission. |

The engine reads bro.json with a real JSON parser for these keys. A key of the
wrong type is skipped with a warning, with two exceptions that fail the launch
with a message saying what is wrong: a bro.json that is not a JSON object, and
a `permissions` that is not a list of capability names (a misspelt capability
would otherwise be denied without anyone learning why). The id `bro` is bro's
own and no app's.

**Window title.** The window opens titled with `name`, then follows the page's
title: its `<title>` once it loads, and every later `document.title = ...`
(an empty title shows `name` again). `bro.window.setTitle()` sets it directly.
The window key `title` is a fixed title instead: it wins over both and the
window ignores `document.title`. Without `name` or `title` the window is "Bro".

**Transparent, click-through windows.** Two window keys make an overlay: a
layer over other applications that draws annotations or widgets and lets the
rest of the desktop be used through it.

| Key | Meaning |
|---|---|
| `transparent` | The window composites with per-pixel alpha over whatever is behind it: where the page paints nothing (a transparent `html` and `body` background) the desktop shows through, and translucent CSS (rgba, `opacity`, shadows) blends with it. Fixed when the window is created. `bro.window.transparent` reads whether it took (it needs the GPU presentation and a window system that offers it). |
| `clickThrough` | Pointer input over a point the page would not hit (no element there, or `pointer-events: none` all the way down; `<html>` and `<body>` never count) goes to whatever lies beneath the window, other applications included; over an element, the window takes it as usual. Steer it with CSS alone. `bro.window.clickThrough` turns it on and off at run time. |

```json
{
    "name": "Pointer Notes", "width": 480, "height": 320,
    "transparent": true, "clickThrough": true, "borderless": true, "alwaysOnTop": true
}
```

```html
<html style="background: transparent">
<body style="margin: 0; background: transparent">
  <!-- drawn over the desktop, never in the way -->
  <div style="position: absolute; left: 20px; top: 20px; width: 200px; height: 120px;
              border: 3px solid rgba(255, 64, 64, .9); border-radius: 12px; pointer-events: none"></div>
  <!-- takes clicks -->
  <button style="position: absolute; right: 16px; bottom: 16px" onclick="bro.quit()">Close</button>
</body>
</html>
```

How each window system does it, and what it costs, is in
[window-api.js](window-api.js) under `bro.window.clickThrough`.

## The command line

```
bro [bro flags] <app-dir | app-id> [app arguments...]
```

Everything after the app directory is the app's: `bro.app.argv`. bro takes
out only its own flags (`--no-splash`, `--splash`, `--drm`,
`--new-instance`, `--notification <args>`, `--notification-activated`,
`--scheduled <name>`, `--grant <caps>`), and only before a `--`. The `--` itself is passed through,
so `bro ~/apps/term -- vim notes.txt` gives the app `["--", "vim",
"notes.txt"]`. `bro.app.cwd` is the directory the app was started from.

Under `bro-headless <dir> [script.js] -- args...`, argv is what follows `--`.

An installed app can be named by its id instead of its path (`bro
org.example.Notes`). bro looks it up in the install roots below.

## Per-app directories and the log

Keyed by the id, created on first read:

| | Linux | Windows | macOS |
|---|---|---|---|
| `bro.app.configDir` | `$XDG_CONFIG_HOME/<id>` | `%APPDATA%\<id>` | `~/Library/Application Support/<id>` |
| `bro.app.dataDir` | `$XDG_DATA_HOME/<id>` | `%APPDATA%\<id>\data` | `~/Library/Application Support/<id>/data` |
| `bro.app.sharedDir` | the data folder | `%ProgramData%\<id>` | `/Users/Shared/<id>` |
| `bro.app.cacheDir` | `$XDG_CACHE_HOME/<id>` | `%LOCALAPPDATA%\<id>\cache` | `~/Library/Caches/<id>` |
| log | `$XDG_STATE_HOME/<id>/<id>.log` | `%LOCALAPPDATA%\<id>\<id>.log` | `~/Library/Logs/<id>/<id>.log` |

`BRO_APP_HOME=<dir>` puts all four under `<dir>/{config,data,cache,log}`. Tests
and portable installs use it to keep an app away from the user's own state,
the settings it keeps: under
`BRO_APP_HOME` those live under `<dir>/config`, not the user's own
store, and no session bus is listened to. (When hosted in `helm`, desktop
settings stored via `bro.conf` follow the same rule.)

An app with a declared `id` also keeps bro's own per-app settings (window
geometry, engine preferences; [settings.md](settings.md)) in
`<configDir>/bro_settings.json` rather than beside the executable. Its stdout
and stderr go to the log (`bro.app.logFile`). A second instance that finds the
log taken (`--new-instance`, or an app without `singleInstance`) writes
`<id>-<pid>.log` beside it. Those are pruned at every launch: a `<id>-<pid>.log`
no running process is writing is deleted, except the newest five, kept for a
look after a crash. (The anonymous `bro.log` / `bro-<pid>.log` in a working
directory follow the same rule.)

When bro's output was sent to a file or a pipe (`bro app > out.txt`,
`bro app 2>&1 | grep WARN`), what goes to the log goes there as well, up to 50
ms later. A terminal gets nothing; read the log.

## Crash reports

A windowed bro arms the crash handler (`util/crash_handler.h`) before
anything else. A crash writes a report to the log: the exception or signal,
the faulting address and a stack, symbolised where the PDBs sit beside the
executable, else module+offset. It also writes a minidump of every thread
to `<id>.dmp` beside the log (Windows). Then the crash goes on to the
system's own handling (Windows Error Reporting), as it would without the
handler. A run that returns from `main` ends its log with `bro: clean exit`.

The next launch of the app, before it truncates the log for itself, keeps
the previous log in `crashes/` beside it as `<id>-<time>.log` (with its
`.dmp`) when it holds a crash report or lacks the clean-exit line (a run
killed outright, or one that hung and was ended). A log another running
instance still writes is left alone. It is kept whether or not anything
sends it. An app without an id (its log `bro.log` in the working
directory) is kept the same way, in `crashes/` in the user's bro cache
(`%LOCALAPPDATA%\bro`, `~/Library/Caches/bro`, `~/.cache/bro`), its dump
written as `bro-last.dmp` there; the new log's first lines say where the
last one went.

A window whose page thread stops letting the OS in is caught by the hang
watchdog (`engine/hang_watchdog.h`; time spent in the OS's own modal loops,
a window dragged or resized, does not count). After 5 s it logs the stall,
what the GPU had done (its finished and issued tickets, a lost device, and
the scene pass a hung GPU was stuck in, from markers each pass leaves:
`render/gpu_breadcrumbs.h`), the page thread's stack (Windows x64 and arm64
macOS), and a minidump of every thread at the crash dump path. After 20 s the
process exits with code 3, unless a debugger is attached or the page thread is
waiting on the driver's start-up work (creating the GPU device, or loading the
pipeline cache), so the next launch keeps
that log and dump as above. A device lost to the GPU's own watchdog names
the same pass in its error.

`"crashReports": "<url>"` in bro.json (an app's, or a project root's for every
app in it) sends what was kept: from a background thread at launch, each
report is POSTed to `<url>?report=<name>&file=log` (the log's last 4 MB, as
text), then `&file=dmp` (the minidump, up to 64 MB), with headers
`X-Bro-App`, `X-Bro-App-Name`, `X-Bro-App-Version`, `X-Bro-Engine` (the engine
build), `X-Bro-Host` (the computer's name) and `X-Bro-Report-Kind` (`crash`
or `unclean-exit`). A report the receiver accepted (2xx) is renamed
`*.sent`, and the newest five sent ones stay. One it did not take (no
network, receiver down) waits for a later launch. The engine sends it, not
the app, so no capability is asked for.

`scripts/crash-receiver.js` is a receiver: plain Node, no dependencies. It
stores each report under `<dir>/<app>/<name>/` (`log`, `dmp`, `meta.json`)
and lists them at `/`. `scripts/crash-receiver.service` runs it as a
systemd user service. Anyone who can reach its port can send and read
reports, so it belongs on a private network.

A minidump is read against the PDBs of the exact build that wrote it (the
`X-Bro-Engine` stamp names it). A distribution that ships without PDBs keeps
its build's PDBs to read its reports.

## Single instance

With `"singleInstance": true`, the first launch claims a per-user channel named
after the id: a named pipe plus a named mutex on Windows, and a Unix socket
plus an flock'd lock file in `$XDG_RUNTIME_DIR` elsewhere. A later launch
finds the owner, sends it its argv and working directory, and exits 0. It
does this before any window, GPU or script work, so the hand-off costs a
launcher a few milliseconds.

The running instance gets an `instance` event on `bro.app`:

```js
bro.app.addEventListener('instance', (e) => {
    openTab({ args: e.argv, cwd: e.cwd });   // resolve paths against e.cwd
});
```

bro raises the app's window when a launch arrives. Launches that arrive before
the page listens are held and delivered to the first listener.
`bro --new-instance <dir>` (and `bro.app.spawn(args, {newInstance: true})`)
skips the hand-off and opens a second instance. That is how an app does
"New Window".

A running instance can let go of the channel and take it back:
`bro.app.releaseInstance()` and `bro.app.claimInstance()`. After a release the
next launch finds no owner and opens its own window, taking the channel; a
claim while another instance holds it answers false and leaves it alone. That
is how an app lets a person keep one window to itself.

Under a scratch profile (`BRO_APP_HOME`) the channel is that profile's own, so a
launch under one never hands off to an instance running under another, or
under none.

One app opens another by id with `bro.app.open(id, args)`, on every
platform: the id is found beside the calling app in its project first, else
as `bro <id>` finds it (the install roots), and the stock bro starts it. The
project's copy is the one built and changed with the caller; an installed
app's siblings are the install root's other apps, so it finds those either
way. A single-instance target that is running gets the `instance` event above
rather than a second window. `bro.app.find(id)` says where it would be found.
See [app-api.js](app-api.js).

An instance that has begun to close is handed nothing: a launch meanwhile waits
until its `pagehide` and storage are done, then opens as the running instance.

`bro-headless` claims the channel only with `--single-instance`, so parallel
test runs of one app never hand off to each other.

## Scheduled launches

`bro.app.schedule(id, when, {args, wake})` has the OS start the app at a
time, closed or not and across reboots ([app-api.js](app-api.js)); that is
how an alarm rings with its app closed. The OS runs

```
<executable> --scheduled <name> [<app folder>] <args...>
```

where the executable is the app's own when it was installed with one, else
the stock `bro` with the app's folder (so a folder app that moves or is
deleted no longer launches). `--scheduled` is bro's: the run deletes the OS
entry and bro's record of it before anything else, so each launch happens
once, then runs as any launch does with `args` (a running single instance
gets them as an `instance` event); `bro.app.scheduledLaunch` names it.

| OS | The entry | Missed while off or asleep | `wake` |
|---|---|---|---|
| Windows | a Task Scheduler task `bro-<id>-<launch>-<hash>` in the root folder, the user's interactive token (runs while they are logged on, no elevation) | runs when the machine is back | wakes it |
| Linux | `~/.config/systemd/user/bro-....timer` + `.service`, enabled and started over D-Bus; the service carries the session's display variables from scheduling time | `Persistent=true`: runs at the next login | `WakeSystem=` |
| macOS | `~/Library/LaunchAgents/bro-....plist`, booted into the GUI domain; whole minutes (at `when` or up to a minute after) | runs on wake | no |

bro keeps a record of each beside its other state (`<user data>/schedule/`,
`<BRO_APP_HOME>/schedule` in a scratch profile), which `bro.app.scheduled()`
lists; an entry deleted with the OS's own tools drops out of it.
Scheduling needs the `schedule` capability. `bro-headless` records the
launches and reaches no OS (as `bro.app.open` starts nothing) unless
`BRO_SCHEDULE_OS=1`, and then its launches run `bro-headless` on the app.

## Permissions

An app reaches outside itself only through capabilities granted to it, one
app at a time. The aim is first to contain mistakes: an app that deletes the
wrong folder, or starts the wrong process, can only do so if it was given the
means. Nothing assumes an app is friendly. The catalogue is one table,
`src/engine/capabilities.cpp`:

| Capability | Gates | Kind |
|---|---|---|
| `files` | files beyond the app's own (below), through `fs`, sqlite, `bro.vfs`, `bro.search` and `bro.thumb` alike; `bro.apps`' default apps and recent files. A preview `bro.thumb` hands back (its `path`, in the shared cache in home) of a file the app may read is the app's to read for that run, so an `<img>` of it loads | ask |
| `net` | `fetch`, `XMLHttpRequest`, `WebSocket`, `EventSource`, `net`, `http`'s servers and clients, `WebSocketServer`, `bro.models`' downloads, `bro.net`, `RTCPeerConnection`, the page's subresources over http(s) (`<img>`, CSS `url()`, `@import`, `@font-face`, scripts, `<video>`, `<iframe>`) | ask |
| `spawn` | `child_process`, `bro.app.spawn`, `bro.app.open`, `bro.apps.launch`, `<terminal>` | ask |
| `mic` | `getUserMedia`, `bro.mic`, `bro.listen`, system loopback capture | ask |
| `camera` | opening a camera, and asking what it can do: `bro.camera.open`, `bro.camera.modes`. The cameras' names, and a camera the app feeds itself, need nothing | ask |
| `serial`, `hid`, `bluetooth` | `navigator.serial`, `navigator.hid`, `navigator.bluetooth`: choosing a device and opening it. The app sees only the devices the user chose for it ([devices-api.js](devices-api.js)) | ask |
| `midi` | `navigator.requestMIDIAccess()`: every MIDI port, in and out | ask |
| `env` | `process.env` beyond the variables every app sees (below), changing the real environment, and (Linux) any process's `/proc/<pid>/environ` | ask |
| `mpris` | the `bro.mpris` namespace: media players' state and controls, and publishing one | ask |
| `wl`, `displays`, `clip`, `pulse` | the `bro.<name>` namespace | ask |
| `remote` | letting another computer see and control this one: `bro.remote`, all but `connect()` | ask |
| `remote.view` | showing another computer, or a program on this one, and controlling it: `bro.remote.connect()`. Neither of the two gives the other | ask |
| `schedule` | `bro.app.schedule`: the OS starting the app at a time ([Scheduled launches](#scheduled-launches)) | ask |
| `screen` | the desktop's pixels, other apps' windows included: `bro.window.captureScreen({...})` ([screen-capture.md](screen-capture.md)); the old `captureScreen(path)` of bro's own frame needs nothing | ask |
| `sys.power`, `sys.audio`, `sys.network`, `sys.bluetooth`, `sys.notifications`, `sys.tray`, `sys.processes`, `sys.journal`, `sys.disks` | that member of `bro.sys` (`sys.processes` also `bro.sys.listProcesses`/`killProcess`, and its `ioCounters` is the machine's disk and network counters) | ask |
| `shell` | the desktop shell's role (input routing, the DRM compositor host; `Engine::isShellApp()`) | shell |
| `compositor`, `seat`, `cred`, `portal` | the `bro.<name>` namespace | shell |
| `permissions` | `bro.permissions`, every app's grants ([permissions-api.js](permissions-api.js)) | shell |

Everything else (the DOM, canvas, WebGL, the scene, audio output, timers,
the app's own directories) needs nothing. In a `helm` desktop host, additional
desktop namespaces (`bro.conf`, `bro.sys`, `bro.vfs`, `bro.apps`, `bro.thumb`,
`bro.mpris`, `bro.clip`, `bro.pulse`, `bro.portal`, `bro.cred`) are gated by
their corresponding capabilities (`files`, `mpris`, `clip`, `pulse`, `sys.*`,
`portal`, `cred`).

**Declaring.** `permissions` in bro.json lists what the app may ask for.
Declaring grants nothing; a capability the app did not declare is denied
without anyone being asked; a name that is not a capability fails the launch.

**Asking.** An *ask* capability the app declared and the user has not decided
is asked for when it is used: a prompt names the app and what it tried. A yes
is kept. A no is for that try only: the capability stays undecided, and the
next use after the person has pressed a key, a button or the screen asks
again (until then the app's own retries are refused unasked). Only a denial
the user makes in Preferences, in the shell's settings or with
`bro --revoke-app` refuses without asking. Who shows the prompt: an app
running inline in a host page (an `<appview>`) asks its host page
(`permissionrequest`); otherwise, when a desktop shell serves the session's
prompts, the shell does (below); otherwise a native dialog. A Worker's first
use waits while the main thread asks, at its next turn; a Worker that is
terminated meanwhile stops waiting. `bro-headless` asks a shell serving its
scratch profile (`BRO_APP_HOME`; never the desktop's own shell), and
otherwise answers with `setDialogAnswer`
(docs/headless.md); a run that never chose an answer is refused and nothing is
kept. A gated namespace the app declared but has not been granted is a stub
that asks on first touch, and is the live namespace from then on if allowed.
A refused namespace is a stub: `bro.remote.available === false`,
`bro.remote.reason` says why, and any call throws that reason. A refused
native throws an error naming the capability and the path, command or URL.
Every native that touches a file, starts a process, connects, captures
sound or reads the environment asks one gate, bronze's
(`embed/embed_access.h`), which brokit and every sibling library call and
bro answers from these rules.

**The shell's prompts.** A desktop session may have no native dialog at all
(helm's Wayland-only session has neither zenity nor X), so the desktop shell
shows the prompts itself. A shell (a host granted the `permissions` shell
capability) serves them once it subscribes to `bro.permissions`' `'request'`
([permissions-api.js](permissions-api.js)), and stops when it unsubscribes,
so a shell without a prompt UI never swallows them. The channel is a local
brolink endpoint of application `bro-prompt`: one per user (a `0600` socket
in the user's private runtime directory, `$XDG_RUNTIME_DIR/bro-prompt/session.sock`;
on Windows a pipe per logon session whose DACL admits only the user), both
ends checking that the other runs as the same user. Under
`BRO_APP_HOME=<dir>` the endpoint's name is derived from the scratch profile
(`scratch-<hash>`), so an app run in a scratch profile reaches only a shell
run in the same one, never the user's real shell. An app with no host page
to ask connects there; if nobody listens it falls back to the dialog, as on
any other desktop. Otherwise it sends its name, id, identity and folder, the
capability and what it was trying to do, and waits on its main thread as
the modal dialog does (its window's events pumped; a quit ends the wait).
The shell answers only allow or deny, and the asking app keeps an allow
for its own identity, exactly as with the dialog's answer: the shell never
writes a grant on a requester's say-so, so a process claiming to be another
app can only ever grant itself. A request the shell drops, a shell that
stops serving or goes away, and an app that quits mid-prompt are no answer:
refused, nothing kept, asked again at the next use. The shell names the
capability from its own catalogue, never from the requester's text, and
drops a request for anything that is not an ask capability.

**In the app's own Preferences.** Preferences > Privacy (Ctrl+,) shows the
running app's declared capabilities with the user's answer to each, when
each was last used, and the paths picked for it, and changes them: Allow,
Ask or Deny per capability, Forget per path, and once there are answers a
button that takes them all back. Only the
user's own clicks there change anything (docs/system-panels.md,
`__bro.privacy`); the app's script cannot.

**While the app runs.** Every bro process reads the grant store again
within a quarter second of a change: `bro --revoke-app` in a terminal, the
shell's `bro.permissions.set`, another app's prompt being answered. A
capability taken back (denied, reset to ask, or granted only by dev mode
when it is turned off) is revoked at once. Its calls throw an Error named
`PermissionRevoked` (code `EACCES`, or `ERR_ACCESS_DENIED` for the network),
a function kept from a gated namespace refuses like the namespace, and what
the app holds open under it is closed with that error: a microphone capture,
a socket, server or WebSocket, a child process or `<terminal>`, a watcher.
A picked path taken back closes what is open under it the same way. One
granted while running works at its next use. A process records when it last
used each capability (`usage.json` beside the store, written within a
minute and at once on a capability's first use in a run), which the
listings show.

**The environment.** Without `env`, `process.env` shows an app the
variables that say who the user is, the locale and time zone, the terminal
and desktop session, where the standard folders are, `PATH`, and bro's own
`BRO_*` switches; every other variable reads as unset, since tokens and
passwords live there. A variable the app sets or deletes without `env`
changes only its own view of the environment, which its child processes are
given; the real one (what bro and its libraries read) is unchanged. A
granted `spawn` starts programs with the whole environment, so it reveals
it too.

**Shell capabilities** are never asked for and never granted by the user's
store or dev mode: only the host executable grants them. helm's main grants
its UI every capability.

**Files.** Without `files` an app writes only its own config, data, cache and
log directories ([Per-app directories](#per-app-directories-and-the-log)),
the OS temp directory, and what the user picked; it reads anywhere outside the
user's home but, under the home, only those, its own folder, bro's resources
and `/lib`, and the model directories (`bro.models.dirs`). With `files` it
reads and writes anywhere. A file or folder the user picks in a file dialog
(open, save, folder, sync or async) or drops on the window is the app's to
read and write from then on (a folder with everything in it), kept with its
grants; the web's pickers and dropped handles
([file-system-api.js](file-system-api.js)) are granted the same way, and the
private folder of `navigator.storage` is in the app's data directory. A
preview `bro.thumb` makes of a file the app may read is the app's
to read for the run (the library tells the gate, bronze's
`AccessKind::ReadDerived`), never kept. Paths are resolved (`..`, links) before deciding. No app writes bro's
own state (the grant store and usage file, the install roots, bro's
executable and resource directories), with `files` or without. On Linux no
app reads a process's memory (`/proc/<pid>/mem`) or writes this process's
own `/proc` entries, and a process's `environ` is `env`'s.

**Identity.** An app run from an install root (a folder named by its id,
[below](#installing-and-how-launchers-find-apps)) is the install record
`install:<id>`; any other is its canonical folder, `path:<dir>`. The id in
bro.json alone identifies nothing, since any app can claim one. `bro
--install` records a hash of what it installed beside it
(`<root>/<id>.install.json`: each file's size, time and SHA-256, and the
tree's), and the user's decisions for an install are kept with that hash.
An install that is no longer what was installed asks again: its decisions
and picked paths are forgotten. A launch checks the record by a stat of
each file, no reads (about a millisecond for a small app); a file added,
removed or changed in size or time costs a hash of the tree then. Content
changed with its size and time put back is found after launch, by a hash of
the tree on a background thread, which takes the grants back while the app
runs. Installing again is new content, decided anew. A `--link` install
records no content (it is a checkout being worked on): its grants hold
across edits and attach to where the link points.

**The grant store** is `grants.json` in bro's config directory:
`$XDG_CONFIG_HOME/bro` (`~/.config/bro`), `%APPDATA%\bro`,
`~/Library/Application Support/bro`, or `<dir>/bro` under `BRO_APP_HOME=<dir>`.
It maps each identity to its decisions and picked paths, and holds one global
`devMode` flag. **Dev mode** grants every app every ask capability it declares,
over the user's denials, never a shell capability, and is logged loudly at
every launch.

**Managing.**

```
bro --permissions [<id|dir>]        # the store, every app (or one): decisions, last uses, install state
bro --grant-app <id|dir> <cap>      # allow
bro --revoke-app <id|dir> <cap>     # deny (a running app has it revoked at once)
bro --reset-app <id|dir>            # forget every decision and picked path: it asks again
bro --dev-mode on|off
```

A host grants capabilities outright for one run with
`--grant <cap>[,<cap>...]` on `bro`, `bro-headless` or `bro-server` (`--grant declared` is
everything bro.json declares), logged loudly: what tests and development use.
Inside an app, `bro.app.permissions` reports `{declared, granted, denied,
undecided}` and `bro.app.requestPermission(name)` asks now
([app-api.js](app-api.js)); the shell manages every app through
`bro.permissions`.

Every native that opens a path the app named asks the same `fs` policy:
the siblings' loaders, encoders and savers (mesh, image, audio, the model
loaders), media and video, screenshots and captures, and the page's subresources from
disk (`<img>`, CSS `url()`, `@font-face`, `@import`, `<iframe>`, `<video>`,
`Worker` scripts), which are answered from what is decided and never
prompt. `bro.net`'s sockets ask `net`; reaching another engine's control
endpoint (and seeding file-dialog picks via `pick`) asks `spawn`. The test harness is not the
app: under `bro-headless` the driver's own functions (`screenshot`,
`writeFile`, `controlCommand`'s output files and `launch`,
`perf.loadShaderSet`) act for the developer running the script and ask
nothing of the app's grants ([headless.md](headless.md)); a windowed bro,
which installs them for its self-tests, gates them like `fs`.

**Not gated yet:** a granted `spawn`, which runs programs with the user's
full rights; and what a deputy opens for the app (an MPRIS player's
`openUri`, the Steam overlay's web page, Steam networking).

## Installing, and how launchers find apps

Installed folder apps live in one directory per app, named by id:

| | user | system |
|---|---|---|
| Linux | `$XDG_DATA_HOME/bro/apps/<id>` (`~/.local/share/bro/apps`) | `$XDG_DATA_DIRS/bro/apps/<id>` (`/usr/local/share/bro/apps`, `/usr/share/bro/apps`) |
| Windows | `%LOCALAPPDATA%\bro\apps\<id>` | `%ProgramFiles%\bro\apps\<id>` |
| macOS | `~/Library/Application Support/bro/apps/<id>` | `/Library/Application Support/bro/apps/<id>` |

Under `BRO_APP_HOME=<dir>` the one install root, user and system alike, is
`<dir>/bro/apps`: a test or scratch profile neither finds the machine's
installed apps nor installs over them. What an install registers stays in the
profile too (desktop entries in `<dir>/applications`, Start menu shortcuts in
`<dir>/Start Menu/Programs`), so the real launchers never list a scratch app.

```
bro --install <app-dir> [--link] [--system] [--exec <bro>] [--no-exe]
bro --build-exe <app-dir | id> [--out <exe>] [--force] [--system] [--quiet]
bro --uninstall <id> [--system]
bro --list-apps
bro --desktop-entry <app-dir> [--exec <bro>]
```

`--install` copies the folder there (leaving out `.git`), replacing a previous
copy atomically. An app inside a project (see
[projects.md](projects.md#a-project-holding-several-apps)) gets the project's
`lib` copied in as `<id>/lib`, so `/lib/...` imports keep resolving; an app
with its own `lib/` keeps it. `--link` symlinks the folder instead, which suits
a checkout you are working in, and the linked app finds its project through
the link. Then it builds the app's own executable (next section) and
registers it with the system:

- **Linux:** a FreeDesktop desktop entry,
  `$XDG_DATA_HOME/applications/<id>.desktop` (`--system`:
  `/usr/local/share/applications`), whose `Exec=` is the executable. Any
  launcher reading the standard directories lists the app: `bro.apps`, helm's
  launcher, a GNOME or KDE menu. None needs a special case.
- **Windows:** a Start menu shortcut,
  `%APPDATA%\Microsoft\Windows\Start Menu\Programs\Bro Apps\<name>.lnk`
  (`--system`: the machine's Programs folder), that starts the executable
  under the app's AppUserModelID (the id). The running window carries the
  same id, so the shortcut, a pinned taskbar button and the window are one
  taskbar group, with the app's icon.
- **macOS:** an ad-hoc signed `~/Applications/<Name>.app` bundle (`--system`:
  `/Applications/<Name>.app`) carrying `Contents/Info.plist`, `.icns` icon,
  and `Contents/MacOS/<slug>`, alongside `bin/<slug>` and `<slug>.aot`.

The entry looks like this:

```ini
[Desktop Entry]
Type=Application
Name=Notes
Exec=/home/j/.local/share/bro/bin/org-example-Notes %F
TryExec=/home/j/.local/share/bro/bin/org-example-Notes
StartupWMClass=org.example.Notes
Categories=Utility;TextEditor;
MimeType=text/plain;text/markdown;
SingleMainWindow=true
X-Bro-App=/home/j/.local/share/bro/apps/org.example.Notes
Actions=new-window;

[Desktop Action new-window]
Name=New Window
Exec=/home/j/.local/share/bro/bin/org-example-Notes --new-window
```

`StartupWMClass` is the id, which is also the window's app_id, so a launcher
matches running windows to their entry. With `--no-exe`, or where no
executable can be built (a bro without `bro-app-stub`),
`Exec=` runs the folder under bro instead: `Exec=/usr/bin/bro
/home/j/.local/share/bro/apps/org.example.Notes %F`. `--exec` names that bro;
the default is the bro running the command. `--desktop-entry` prints this
folder form and writes nothing.

## The app's executable

Every installed app gets a small executable named for it: the id with its dots
made dashes (`helm.calculator` → `helm-calculator`, `helm-calculator.exe`),
in `bin/` beside the install root (`~/.local/share/bro/bin`,
`%LOCALAPPDATA%\bro\bin`). It is what makes the app itself to the system:

| | |
|---|---|
| process name | the executable's name (`ps`, `top`, Task Manager, `pgrep helm-calculator`) |
| window class / app_id | the id (Wayland `app_id`, Windows AppUserModelID), as for any app with an id |
| icon | Windows: embedded in the executable (every size, from the manifest's icon); Linux: the desktop entry's `Icon=` |
| name and version | Windows: the executable's version resource (`FileDescription`, `ProductVersion`) |
| control endpoint | `<id>-<pid>` ([agent-control.md](agent-control.md)) |

It holds no engine. It loads libbro, the one engine library every bro process
maps (BUILDING.md, "The engine library"), and runs the app in its own
process. `bro.app.executable` is its path (`""` when the app runs as a folder
under bro). Its arguments are all the app's (`bro.app.argv`), apart from
bro's own few flags before a `--`; the folder is built in.

It refers to the installed folder rather than holding the app, so editing the
installed copy needs no rebuild. What it is built from is the app's identity:
`bro.json` and the icon. Its cache key is a hash of those and the engine
build (`bro_engine_version`), and `bro --install` / `bro --build-exe` rebuild
it only when either changed (`--force` rebuilds anyway).

**When it is out of date it still starts.** An executable built against
another engine build (bro was rebuilt or upgraded), or whose app's `bro.json`
or icon changed since, does not run as itself: it starts `bro --build-exe` in
the background to replace itself, and hands this launch to the stock bro
beside the engine as a folder (`bro <app-dir> <args>`), so the app opens
either way. The next launch runs the fresh executable. If the engine library
itself is gone or speaks another entry ABI, the executable runs the folder
under the stock bro its identity names. It never fails to start for want of a
matching engine.

**Development stays a folder.** `bro <dir>` is the edit loop: hot reload, no
build, no install. The executable is for what is installed.

Built on the machine the app is installed on, with no compiler: the
executable is a copy of `bro-app-stub` (shipped beside libbro) with the
app's identity stamped into it, and on Windows its icon and version
resources written with the system's own resource updater. BUILDING.md has how
and why.

## Updates

A bundled app (`scripts/bundle-app.sh`) can fetch newer versions of itself,
bro included, from any web server that serves files. Windows only: elsewhere
an `update` in bro.json does nothing. The app's bro.json says where from, and
whose:

```json
"update": { "url": "https://example.org/notes/", "key": "MFkwEwYHKoZI..." }
```

`app` in it names the app in the list, when that is not the `id`.

```
bro --update-key <file>                # makes a key pair there (or reads it); prints the public key
scripts/bundle-app.sh <app>            # <Name>/, a version with the time as its number
bro --publish-update <Name>/ --key <file> --to <folder to serve>
```

The first bundle is given out by hand; every later one is published. Whoever
has the key file can put a program on every computer that has the app, and
without it no copy given out can be updated: keep it off the server, and keep
a second copy of it. Sign the executables, if they are to be, before
publishing: the list holds each file's hash.

**The folder.** `<Name>.exe` is a small launcher (`bro-launcher`), and each
version is a whole folder beside it, `versions/<number>/`, that is not changed
once it is there. `versions/state.txt` says which one to start. The app's
identity for permissions leaves the version out, so what it was allowed holds
for the next one too, and a pinned taskbar button starts the launcher. The
launcher hands its arguments on, and all of them are the app's.

**Fetching.** A few seconds after the first frame, and every six hours, a
thread of the running app reads `<url>/update.json`: the list of a version's
files with their sizes and SHA-256, signed (ECDSA P-256). Nothing in it is used
before the signature is found good. A list that is not newer than the running
version, or than one that was refused, is no news, so an old list sent again
changes nothing. The version is put together beside the others: a file the
running one has the same is linked, the rest is fetched packed and checked
against the list. A download cut off is taken up again the next time. If two
copies run, one fetches. The server needs no https for this to be safe, though
over http others on the way see what is fetched.

**Starting it.** The next launch with no other copy running starts the new
version, and the launcher stays until that has shown its first frame. If it
ends with an error before, it is refused for good and the one before is started
in its place. The version before is kept; older ones are deleted. A
folder that cannot be written keeps the version it has.

`bro.app.update` ([app-api.js](app-api.js)) tells the app how it goes and
restarts it into the new version. `--publish-update` writes every file once, by
its hash, the list last, and deletes what neither this list nor the one before
names.

**Apps kept by another app.** `bro.app.versions` does the same for apps that
an app keeps for a person, on a shelf of its own: `fetch` brings the newest
version into a folder, and the system is told nothing. Such an app is bundled
without the engine (`--no-engine`), and runs on that of the app that keeps it:
`bundle-app.sh --bro` puts a plain `bro.exe` into the bundle for it.
`--update <address> <public key>` gives a bundle what its app's bro.json does
not say.

## Ahead-of-time scripts

Beside the executable sits its AOT directory, `<executable>.aot`
(`helm-calculator.aot`): the page's scripts compiled ahead of time into
shared libraries the executable loads, so a launch runs machine code from a
file mapped like any other library instead of compiling the page.

**Built on the app's first run.** `bro --install` and `bro --build-exe` run
`bro-headless <app> --aot-build <dir>` after stamping the executable. That
headless engine sets up the page's realm exactly as a launch does (host
globals, natives, module roots) and, instead of running each script unit (the
classic scripts together, then each module script), compiles each unit that
has a PROFILE through bronze's evaluator, the same front end the JIT compiles
from, to a module built on it. A unit without one waits (`aot.txt`: `waiting
for its profile`): there is no module built on nothing.

A unit's profile is its first run. With no module, the unit compiles in
process TO BE HARVESTED (bronze `EvalOptions::harvestOutPath`): lowered as
its module build lowers, so the run's records name the build's sites, and
counting in every tier, interpreter to optimized code, what a module made to
be harvested counts (function entries and loop iterations, call counts, the
slow paths and arms that ran, which object layouts each property access met,
which functions each call reached, allocation sites' promotions (bronze's
inline-cache harvest). The counting costs the first run some
speed; it is not served from or stored in the [code cache](code-cache.md).
When the page is hidden or the app quits, the harvest is written beside the
modules as the unit's profile (`<unit>.tfb`) and `bro --build-exe` starts in
the background, so the second launch runs the module (`aot.txt` says `built
... on its profile, C of F functions cold`). A launch that finds a profile
whose module is not built yet runs the unit compiled, as a folder launch
does.

The build compiles the unit as a whole program: bronze's ahead-of-time
optimizer (direct calls it can predict, slots it can name) runs over it,
which the JIT never does, and on the profile accessors and methods the run
resolved are called directly or inlined, slots it found are read at fixed
offsets, each behind a guard, so a run that differs from the profile is
slower at that site and never wrong. The functions the run never entered are not compiled: the module
carries their code for bronze's interpreter, which runs them when first
called and compiles any that turn hot as the JIT does; those it entered only
a few times (start-up code) are compiled small. A module counts how often each cold function is entered; a run that
entered one more than about once a frame (64 a second of the run, and at
least 4096 times) shows the profile was too thin a run (an app closed two
seconds after it opened): at its end the unit's profile and record are
dropped, and the next launch is harvested again. A profile belongs to one
build of one text: after an edit or a new engine whose compile no longer
matches it, the stale one is dropped (`stale profile dropped`) before
anything is compiled, and the cycle starts over.

The module image is written by brass's own PE / ELF / Mach-O writer: **no compiler or
linker is needed on the machine**, on Windows, Linux, or macOS. A unit whose module is
still current is kept, unless another engine build wrote it: a new engine
compiles every unit again, so a compiler's fixes and improvements reach an
installed app with the engine that carries them. The build's own log is
`build.log` in the directory, and
`bro --exe-info` prints its summary as `aot.*` lines. A unit that fails to
compile is reported and simply runs on the JIT.

**Checked at every launch.** Each unit has a record (`<unit>.bzm`) beside its
module (`<unit>-<stamp>.dll` / `.so`) naming everything the compile read: the
unit's text and compile options (the key the [code cache](code-cache.md)
uses: host globals, natives manifest, module registry, environment), the
digest of every source file and how each import resolved, and the bronze
runtime ABI. Before a unit runs, the record is checked against the unit as it
is now and the module's own ABI stamp against the engine's. Any difference
(an edited script or import, another engine build, another host-global list)
and the log says why (`aot: the ahead-of-time module for ... is out of date
(...)`), the profile goes with the record, and the unit compiles in process
to be harvested, as on its first run. A module never runs a program other
than the one the JIT would compile.

Compiled code is a first-class citizen of the runtime: each module registers
its code ranges and stack maps when it loads, so stack traces name its
functions and lines, the GC walks its frames, and `bro.profiler` reports its
functions with tier `aot`. `eval`, `new Function` and `import()` of code not in
a module still compile in process. `bro.app.startup.page.codeCache` is `'aot'`
when the page's first unit ran from its module.

**Workers.** A dedicated Worker's script is a unit of its own and goes
through the same cycle on the worker's thread (`bronze_host/app_aot.h`,
`loadWorkerAotUnit`): with no module its first run compiles to be harvested,
and the harvest is written as the worker ends, while its realm still runs:
only then are the thread's own caches folded in. A harvest is the union of
every instance of one script, so a pool leaves one profile: every instance
writes the unit's one file, and the last to end renames it onto the profile.
Each thread writes only the units it ran, measured on its own heap (bronze
keeps shapes per thread). Beside the profile goes a sidecar, `<unit>.worker`,
naming the script, its base path and whether it is a module worker. The build
reads the sidecars and builds each unit in a worker realm set up exactly as
the worker's run sets it up (a worker thread in build mode), so its record
matches the run's inputs; `aot.txt` lists them as `worker<N>=` lines beside
the page's `unit<N>=`. A unit whose script is gone is dropped at the next
build. The page's harvest is written at `pagehide` and the workers' as they
end, after it, so the rebuild waits for the last harvesting worker and one
build reads them all. A worker made from a `blob:` or `data:` URL has no file
to be the unit of and always compiles; so do the scripts `importScripts`
loads.

**Child compartments (`<appview>` / `<iframe>`).** Each `<appview>` or
`<iframe>` sub-document compiles into its own AOT subdirectory under the app's
AOT tree (e.g. `appview-<digest>/` or `iframe-<digest>/`) carrying a
`.compartment` marker file. When built (`--aot-build`), bro initializes that
compartment with the child's host globals and `/app` mount override (using an
`AppView` identity when marked `.compartment`), keeping child-app harvests and
modules isolated from the parent page's realm. Parallel compilation across units
in `--aot-build` defaults to half the hardware threads clamped `1..4` and can
be tuned with `BRO_AOT_THREADS`.

**Built-in JS PGO (`BRO_JS_HARVEST_DIR` / `BRO_JS_PROFILE_DIR`).** Engine-owned
built-in JS modules (`src/bronze_host/js/*.js`) support two-stage profile-guided
AOT in CMake: configure with `-DBRO_JS_HARVEST_DIR=<dir>`, exercise
representative workloads so `writeInlineCacheHarvests()` flushes matching `.tfb`
files, then rebuild `bro_bronze_js` with `-DBRO_JS_PROFILE_DIR=<dir>` (or run
`scripts/harvest-builtin-js.sh`).

**The folder is unaffected.** `bro <dir>` never looks at an AOT directory: the
edit loop, hot reload and the code cache work as before.

**Where it can move.** The images are position-independent and name only the
engine's runtime library and `$ORIGIN` (Windows: the loader's own search), so
they carry no build-machine paths of their own. They do name the app folder:
module URLs, `import.meta.url` and stack-trace file names are the absolute
paths the page had at build time, and the record checks them. An AOT
directory therefore belongs with an app folder at the path it was built for
(the installed copy, which is what `--install` builds against).

On macOS, `--install` writes both the stamped executable in `bin/<slug>`
(with its external `<slug>.aot` directory beside it) and an ad-hoc signed
`~/Applications/<Name>.app` bundle (`/Applications/<Name>.app` under
`--system`) whose inner binary points `aot=` at that external `.aot` directory
so the signed bundle never mutates at run time.

**Servers.** `bro-server --aot <dir> <app> [script]` gives a dedicated
server the same cycle: its script is the app's one unit (the page is not
run), its first run from `<dir>` is harvested, and as the server ends it
starts `bro-server <app> <script> --aot-build <dir>` in the background, so
the next start runs the module ([server-api.js](server-api.js)).

## How a page loads

A page loads as a browser loads it: `document.readyState` is `loading` while
the classic scripts run, in document order, each its own task (an uncaught
exception in one is reported to `window.onerror` and the log, and the next
script still runs); then `interactive` (`readystatechange`), the module
scripts, `DOMContentLoaded`, `complete` (`readystatechange`) and the window's
`load`, which reaches `window.onload` even when a module script set it.
Scripts inside HTML comments (IE conditional comments included) do not run.
An external classic script fires `load` at its element after it ran; one
that is missing, unreachable or refused by the app's permissions (an
`http(s)` script without `net`) fires `error` in its place, and the page goes
on with the next script. Each `<link rel=stylesheet>` fires `load` or `error`
the same way once the classic scripts ran. Event handler content attributes
(`onclick="..."`, `onerror="..."`) run with `this` the element and `event` the
event, and `return false` cancels it. A name in one is looked for in the
element, its form, the document and then the globals, as on the web:
`onclick="submit()"` submits the button's form. A classic script element
inserted by script runs: an inline one at once, inside the call that
connected it, one with a `src` on a later task, then `load` or `error`;
innerHTML's scripts never run, `createContextualFragment`'s do, and an
inserted module script does not run.
What a classic script declares with `let`, `const` and `class` at its top
level is found by name from every other script of the page, inline handlers,
modules, `new Function` and an indirect `eval`, though not on `window`. A
script that declares such a name again throws a SyntaxError before any of it
runs. A `const` or a class read from another script costs what a global does;
a `let` costs a call, so a loop in one script is best kept off another's.
`eval(text)` runs in the scope of its caller, a module's or a function's
included, and `(0, eval)(text)` in the global one; a function with an `eval`
in it, and the functions inside that one, run slower.
`document.currentScript` is the classic script running (null in a module
script and after the scripts), and a script's `src` reads as an absolute
URL. `<base href>` is the base of the page's relative URLs (and
`node.baseURI`). A
`<script type="importmap">` maps bare specifiers for the page's module
scripts, static and dynamic imports alike: an exact key to a file, a key
ending in `/` to a folder; a scope's entries apply page-wide unless they
remap a top-level key, and a target on the network is skipped.

The page's URL is `bro://app/<path>` (the app folder's `index.html` is
`bro://app/`, an iframe's page carries its `src`'s query and fragment).
`history.pushState` / `replaceState` change it in place (same origin only,
else a `SecurityError`) with a clone of the state (a `DataCloneError` for one
that cannot be cloned). `back` / `forward` / `go` run once the script is done,
through the page's entries and its iframes' together, and fire `popstate`; a
fragment change fires `popstate` and then `hashchange`, and navigating (`location.href = ...`,
`assign`, `replace`) to another page of the app loads it in place of the
current one: the app realm reloads with that page, an iframe reloads its
frame alone. An `http(s)` URL opens in the system browser.

The classic scripts are classic scripts as the web has them, though bronze
compiles them as one unit: each script's top-level `var` and `function`
declarations are properties of the global object, made as that script starts
(`var x` and `window.x` are one thing, and a function of a later script is
not defined yet while an earlier one runs); `let`, `const` and `class` are
shared by the scripts without being properties; and top-level `this` is
`window`. The page's classic scripts all run sloppy: a `"use strict"` at the
top of one is not taken as its directive, as the scripts are one unit (an
inserted script's is). A `var` naming a host
global assigns through it (`var name = 42` makes `window.name` the string
`"42"`) or, for a read-only one such as `document` or `top`, leaves it as it
was. An inserted classic script, an iframe's classic scripts, and a classic
worker (`new Worker(url)` without `{type: 'module'}`) and the scripts it
`importScripts` are classic scripts too. Module scripts, headless driver
scripts, `bro-ctl eval` and `-e`, `eval()` and `new Function` are units of
their own: their top-level declarations are their own bindings while they
run, and bronze copies the `var` and `function` ones onto the global object
once the unit has run.

## Startup cost

`bro <dir>` compiles the page's scripts in process at boot (bronze, tiered
JIT). The compiled code is cached on disk ([code-cache.md](code-cache.md)), so
the second and later launches skip the compile. An installed app's executable
runs its page from modules built on its first run's profile ("Ahead-of-time
scripts", above).

Every launch logs its time to the first presented frame, measured from just
before `main()`: `app <id>: first frame N ms after start` (in the app's log
file).
