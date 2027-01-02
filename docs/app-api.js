/**
 * =============================================================================
 * bro.app - The Running App: Identity, Launch, Directories, Single Instance
 * =============================================================================
 *
 * What the runtime knows about the app it is running, from its bro.json
 * (docs/apps.md) and its command line. A folder with a bro.json and a
 * page is a desktop application: `bro <dir> [args...]` runs it, and bro.app is
 * everything such an app would otherwise need native code for - its argv, where
 * its settings and data go, its log file, whether a second launch should hand
 * over to the first, and which capabilities it was granted.
 *
 * (`bro.apps`, docs/apps-api.js, is the other direction: the catalog of every
 * application installed on the machine.)
 *
 * Same in every host: the windowed `bro`, an installed app's own executable,
 * and `bro-headless` (argv is what follows `--`).
 *
 * @example
 *   // A single-instance app: open what a later launch asked for.
 *   console.log(bro.app.id, bro.app.version, bro.app.argv);
 *   const settings = bro.app.configDir + '/settings.json';
 *   bro.app.addEventListener('instance', (e) => {
 *     openFiles(e.argv, e.cwd);            // the second launch's argv and cwd
 *   });
 */

// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * A later launch of a single-instance app, handed to the running one.
 * @typedef {Object} AppInstanceEvent
 * @property {'instance'} type
 * @property {Object} target  bro.app
 * @property {string[]} argv  That launch's arguments after the app directory.
 * @property {string} cwd     The directory it was launched from (resolve
 *                            relative paths in argv against this, not
 *                            process.cwd()).
 */

/**
 * @typedef {Object} AppFileType
 * @property {string} name
 * @property {string[]} mimeTypes
 * @property {string[]} extensions  Without the dot.
 */

/**
 * @typedef {Object} AppAction
 * @property {string} id
 * @property {string} name
 * @property {string[]} args  Passed after the app directory when the action runs.
 * @property {string} icon
 */

// ── Identity ─────────────────────────────────────────────────────────────────

/**
 * The app's id: bro.json's `id` (reverse-DNS such as `org.example.Notes`, or a
 * slug), else the app folder's name reduced to `[A-Za-z0-9._-]`. It is the
 * window's Wayland app_id / Windows AppUserModelID, the name of
 * its desktop entry (`<id>.desktop`), and the key of its directories.
 * @readonly @type {string}
 */
bro.app.id;

/** bro.json `name`, else the id. @readonly @type {string} */
bro.app.name;

/** bro.json `version` ("" when it names none). @readonly @type {string} */
bro.app.version;

/** bro.json `description`. @readonly @type {string} */
bro.app.description;

/** Absolute path of bro.json's `icon`, "" when it names none or the file is missing. @readonly @type {string} */
bro.app.icon;

/** The app directory, absolute (the same as bro.appDir). @readonly @type {string} */
bro.app.dir;

/** The executable running the app (bro, bro-headless, the app's own executable, or a host linking the engine). @readonly @type {string} */
bro.app.exePath;

/**
 * The app's own executable when it was launched through one (an installed
 * app's `helm-calculator`, docs/apps.md "The app's executable"), "" when it
 * runs as a folder under bro. `bro.app.spawn()` starts that executable again;
 * `bro.app.open(id)` starts another installed app through its own when it is
 * up to date.
 * @readonly @type {string}
 */
bro.app.executable;

/**
 * The declared desktop keys of bro.json, as parsed.
 * @readonly
 * @type {{singleInstance: boolean, display: boolean, categories: string[], keywords: string[],
 *         fileTypes: AppFileType[], actions: AppAction[]}}
 */
bro.app.manifest;

// ── Launch ───────────────────────────────────────────────────────────────────

/**
 * The command line after the app directory, verbatim. bro takes out only its
 * own flags (--no-splash, --splash, --drm, --new-instance) and only
 * before a `--`; the `--` itself is passed through. Under bro-headless and
 * bro-server it is what follows `--`.
 * @readonly @type {string[]}
 * @example
 *   // bro ~/apps/editor --line 12 notes.txt
 *   bro.app.argv;   // ['--line', '12', 'notes.txt']
 */
bro.app.argv;

/** The working directory the app was launched from. @readonly @type {string} */
bro.app.cwd;

/**
 * Start another process of this app, detached: `bro [--new-instance] <dir>
 * ...args` from this app's working directory. With `newInstance`, the new
 * process skips the single-instance hand-off and opens a window of its own
 * (what a "New Window" command wants). Returns false headless, or when the
 * process could not be started. Needs the `spawn` capability (docs/apps.md,
 * Permissions); without it, throws the refusal.
 * @param {string[]} [args]
 * @param {{newInstance?: boolean}} [options]
 * @returns {boolean}
 */
bro.app.spawn = function(args, options) {};

/**
 * @typedef {Object} AppOpenResult
 * @property {string} id       The id asked for.
 * @property {string} dir      The app's folder.
 * @property {string} from     Where it was found: "installed" (a `bro --install`
 *                             root, as `bro <id>` finds it), "project" (beside
 *                             this app in its project: BRO_PROJECT_ROOT, else the
 *                             nearest project above this app, else this app's
 *                             parent folder; by bro.json id or by folder name), or
 *                             "self".
 * @property {string[]} command The command line: the stock bro beside this
 *                             executable, `--new-instance` if asked, the folder,
 *                             then `args`.
 * @property {string[]} args   The app's own arguments (its bro.app.argv).
 * @property {string} cwd      The working directory it starts in (this app's).
 * @property {boolean} spawned Whether a process was started (false headless).
 */

/**
 * Open another folder app by its id, on every platform: found beside this
 * app in its project first (the copy built and changed with it), else as
 * `bro <id>` finds it (the install roots of `bro --install`:
 * `%LOCALAPPDATA%\bro\apps` and `%ProgramFiles%\bro\apps` on Windows,
 * `~/Library/Application Support/bro/apps` on macOS, `$XDG_DATA_HOME/bro/apps`
 * and `$XDG_DATA_DIRS/bro/apps` on Linux, `<BRO_APP_HOME>/bro/apps` alone
 * under a scratch profile), and started detached with the stock
 * bro: `bro <dir> ...args`. A single-instance app that is already running
 * gets an `instance` event with these args instead of a second window (bro
 * does the hand-off, as for any launch). Rejects when no app has the id, or
 * the process could not be started. Needs the `spawn` capability: the other
 * app runs under its own grants, but with arguments this app chose.
 *
 * Headless starts nothing: it resolves with `spawned: false` and records the
 * call, which `openedApps()` lists (docs/headless.md).
 *
 *   await bro.app.open('org.helm.Music', ['--play', file]);
 *
 * @param {string} id
 * @param {string[]} [args]
 * @param {{newInstance?: boolean}} [options]
 * @returns {Promise<AppOpenResult>}
 */
bro.app.open = function(id, args, options) {};

/**
 * Where `open(id)` would find the app, without opening it: `{ id, dir, from }`,
 * or null when no app has that id.
 * @param {string} id
 * @returns {?{id: string, dir: string, from: string}}
 */
bro.app.find = function(id) {};

/**
 * Reload an ES module in place without resetting the page DOM or script heap:
 * invalidates bronze's module registry entry for `path`, compiles and executes
 * the updated file in the current realm, retires the previous swapped module
 * handle, and returns the updated module namespace object (see
 * docs/hot-reload.md, "Taking a change in place"). Already-loaded static
 * importers retain their existing live bindings; the returned namespace and
 * subsequent dynamic `import(expr)` / newly compiled units receive the new
 * instance. Accepts `/app/...`, `bro://app/...`, `/lib/...`, or a path relative
 * to the app dir; requires read access to the resolved path.
 * @param {string} path
 * @returns {Object} The reloaded module namespace object.
 * @example
 *   const ns = bro.app.reloadModule('/app/sim/rules.js');
 *   applyUpdatedRules(ns);
 */
bro.app.reloadModule = function(path) {};

// ── Directories ──────────────────────────────────────────────────────────────

/**
 * Settings the user edits. `$XDG_CONFIG_HOME/<id>` (Linux),
 * `%APPDATA%\<id>` (Windows), `~/Library/Application Support/<id>` (macOS).
 * Created on first read. With BRO_APP_HOME set, `$BRO_APP_HOME/config`.
 * @readonly @type {string}
 */
bro.app.configDir;

/**
 * State the app owns. `$XDG_DATA_HOME/<id>`, `%APPDATA%\<id>\data`,
 * `~/Library/Application Support/<id>/data`. Created on first read.
 * @readonly @type {string}
 */
bro.app.dataDir;

/**
 * The app's own, but everybody's on this computer, at a path that is the same on
 * every one: `%ProgramData%\<id>` (Windows), `/Users/Shared/<id>` (macOS);
 * `dataDir` on Linux. What one user puts there others can read but not change on
 * Windows, so be ready for a write that is refused. Created on first read. With
 * BRO_APP_HOME set, `$BRO_APP_HOME/shared`.
 * @readonly @type {string}
 */
bro.app.sharedDir;

/**
 * Data the app can rebuild. `$XDG_CACHE_HOME/<id>`,
 * `%LOCALAPPDATA%\<id>\cache`, `~/Library/Caches/<id>`. Created on first read.
 * @readonly @type {string}
 */
bro.app.cacheDir;

/**
 * Where this process's stdout and stderr (console.*, the engine log) go. An
 * app with an `id` in its bro.json logs to `<state>/<id>.log`
 * (`$XDG_STATE_HOME/<id>/<id>.log`, `%LOCALAPPDATA%\<id>\<id>.log`; a second
 * running instance writes `<id>-<pid>.log` beside it); an anonymous app writes
 * bro.log in its working directory. "" under bro-headless, which logs to its
 * own stdout.
 * @readonly @type {string}
 */
bro.app.logFile;

// ── Startup ──────────────────────────────────────────────────────────────────

/**
 * How long this launch took, in ms since the process started:
 * `{ loadedMs, firstFrameMs }`. `loadedMs` is when the page's scripts had
 * run; `firstFrameMs` when its first frame was drawn (0 until then). The log
 * says the same once: `app <id>: first frame N ms after start (page loaded
 * at M ms)`. bro-headless draws the first frame before its script runs, so a
 * test reads both:
 *
 *   const { loadedMs, firstFrameMs } = bro.app.startup;
 *   assert(firstFrameMs - loadedMs < 250, 'nothing between the load and the first frame');
 *
 * Most of a launch is the engine's (the window, the GPU device, compiling the
 * page); what an app adds shows against an empty page's numbers.
 * `graphics` times the first of those: `windowMs` (creating the window),
 * `gpuMs` (the Vulkan device, the presenter and the drawing) and `totalMs`
 * (both; -1 for a phase that did not run). Headless brings the GPU up on a
 * thread while it creates its window, so `totalMs` is about the longer of the
 * two rather than their sum (the page's host globals, installed meanwhile,
 * are `page`'s, not part of it). `startAtMs` / `readyAtMs` are when the GPU
 * began and was up.
 *
 * While the GPU comes up (headless and windowed alike) bro installs the
 * realm's host globals and compiles the page's first script unit (its
 * classic scripts together, else its first module script) on a thread;
 * the script runs once the device is up. `page` times that: `globalsAtMs` /
 * `globalsMs` (the host globals), `compileStartMs` / `compileEndMs` /
 * `compileMs`, `waitMs` (how long the run waited for the compile to finish),
 * `codeCache` (`'hit'`, `'miss'`, `'off'`, ..., or `'aot'` when an app
 * executable ran the unit from its ahead-of-time module, docs/apps.md, so
 * the compile times are the module's load) and `overlapMs` (how much of
 * that work ran before `readyAtMs`). Every field is -1 (and `codeCache` '')
 * when nothing compiled ahead: a page with no script.
 *
 * A windowed page whose markup has a `<video>` or `<audio>` also opens the
 * audio device on a thread meanwhile (about 90 ms on macOS), which its first
 * media element would otherwise open before the page's script ran. A page
 * that makes its media from script opens the device when it first asks.
 * @readonly @type {{loadedMs: number, firstFrameMs: number,
 *                   graphics: {windowMs: number, gpuMs: number, totalMs: number,
 *                              startAtMs: number, readyAtMs: number},
 *                   page: {globalsAtMs: number, globalsMs: number, compileStartMs: number,
 *                          compileEndMs: number, compileMs: number, waitMs: number,
 *                          codeCache: string, overlapMs: number}}}
 */
bro.app.startup;

// ── Single instance ──────────────────────────────────────────────────────────

/**
 * True when this process holds the app's single-instance channel: bro.json
 * says `"singleInstance": true` and this was the first launch (bro-headless
 * claims it only with --single-instance). A launch made while it runs hands
 * its argv and cwd over, as an `instance` event here, and exits before it
 * opens a window; bro also raises this app's window.
 * @readonly @type {boolean}
 */
bro.app.singleInstance;

/**
 * Listen for launches handed over by later instances. Launches that arrive
 * before any listener are held and delivered to the first one, so a page that
 * subscribes after its startup work still sees them.
 * @param {'instance'} type
 * @param {function(AppInstanceEvent): void} listener
 */
bro.app.addEventListener = function(type, listener) {};

/** @param {'instance'} type @param {function(AppInstanceEvent): void} listener */
bro.app.removeEventListener = function(type, listener) {};

/** One handler, alongside the listeners. @type {?function(AppInstanceEvent): void} */
bro.app.oninstance;

/**
 * Give the instance channel up: later launches stop coming here and open a
 * window of their own (the first of them takes the channel). For an app that
 * lets a person keep one window to itself. singleInstance reads false after.
 * @example
 *   lock.onclick = () => locked ? bro.app.claimInstance() : bro.app.releaseInstance();
 */
bro.app.releaseInstance = function() {};

/**
 * Take the instance channel back, handing nothing to anybody. True when this
 * process now holds it (or already did); false when another instance does -
 * one launched while this one had let go - and in a process that had no
 * channel at launch (an app that is not single-instance; headless without
 * --single-instance). Asking again later (on focus, say) takes it once that
 * instance has gone.
 * @returns {boolean}
 */
bro.app.claimInstance = function() {};

// ── Files ────────────────────────────────────────────────────────────────────

/**
 * Show a file where it lives: the system's file browser opened on its folder
 * with the file selected - Finder on macOS, Explorer on Windows, the
 * freedesktop FileManager1 browser on Linux (else `xdg-open` on the folder). A
 * folder is shown itself. Needs the `files` capability. False when the path
 * does not exist or nothing could be started; headless starts nothing and
 * records the path (`revealedPaths()`, docs/headless.md). To open a file with
 * its default application instead, `window.open` a `file://` URL.
 * @param {string} path
 * @returns {boolean}
 * @example
 *   bro.app.revealPath('/home/me/renders/cut.mp4');
 */
bro.app.revealPath = function(path) {};

// ── Permissions ──────────────────────────────────────────────────────────────

/**
 * The capabilities bro.json declares (`permissions`) and where each stands now
 * (docs/apps.md, Permissions), read afresh on every access. `granted`,
 * `denied` and `undecided` cover the declared capabilities and any the host
 * granted outright (`--grant`, helm). An undeclared capability is denied and
 * never asked for; a declared one nobody has decided is asked for when it is
 * used (a Worker's waits for the answer), or now with requestPermission. It
 * stays undecided when the user says no, and is asked for again at the next
 * use after they press something; `denied` is one they turned off in
 * Preferences (`bro.settings.openPreferences('privacy')` shows where). A gated namespace not
 * granted is a stub: `bro.<ns>.available === false`, `bro.<ns>.reason` says
 * why, and every call throws.
 * @readonly
 * @type {{declared: string[], granted: string[], denied: string[], undecided: string[]}}
 * @example
 *   const p = bro.app.permissions;
 *   if (p.denied.includes('remote')) console.log(bro.remote.reason);
 */
bro.app.permissions;

/**
 * Ask for a capability now, rather than when it is used: shows bro's dialog
 * for a declared ask capability nobody has decided (headless: the
 * `setDialogAnswer` answer, refused without one). A yes is kept; after a no,
 * call it again from a click or a key and it asks again.
 * Resolves with whether the app has the capability: at once, without asking,
 * for one already decided, one not declared, a shell capability (false), and
 * one just refused when the user has pressed nothing since (false).
 * Rejects with an Error for a name that is not a capability.
 * @param {string} name A capability, e.g. 'net', 'files', 'sys.processes'.
 * @returns {Promise<boolean>}
 * @example
 *   // Before showing the download button.
 *   if (await bro.app.requestPermission('net')) startDownload();
 *   else showOffline();
 */
bro.app.requestPermission = function(name) {};

// ── Scheduled launches ───────────────────────────────────────────────────────

/**
 * A launch the OS will start (docs/apps.md, "Scheduled launches").
 * @typedef {Object} ScheduledLaunch
 * @property {string} id        The app's name for it.
 * @property {number} when      When, ms since the epoch.
 * @property {string[]} args    What the launch hands the app (its bro.app.argv,
 *                              or an `instance` event's argv).
 * @property {boolean} wake     Whether it wakes the machine from sleep.
 * @property {string[]} command The command line the OS runs.
 * @property {string} backend   'task-scheduler' | 'systemd' | 'launchd', or
 *                              'recorded' headless.
 */

/**
 * Have the OS start this app at `when`, whether or not it is running then,
 * after a reboot too: an alarm clock's ring, a reminder, a nightly job. The
 * launch is the app's ordinary launch with `args` (bro.app.argv;
 * bro.app.scheduledLaunch says a schedule started it); a single-instance
 * app that is already running gets an `instance` event with them instead.
 * Each launch happens once, and the launch itself removes it; schedule the
 * next one from there. Scheduling an id again moves it.
 *
 * Backends: Task Scheduler on Windows (a task for the user, no elevation),
 * a systemd user timer on Linux, a launchd user agent on macOS, which
 * launches on the minute (at `when` or up to a minute after). A launch
 * missed while the machine was off or asleep runs when it is back; with
 * `wake` the machine wakes for it from sleep (Windows, Linux; not macOS).
 * An installed app is started by its own executable when it has one, a
 * folder app by `bro <folder>`, so moving or deleting the folder breaks the
 * launch. Needs the `schedule` capability; only the app's top-level page
 * schedules. Headless records the launches (scheduled() lists them) and
 * reaches no OS, unless BRO_SCHEDULE_OS=1.
 *
 * @param {string} id   1-64 of letters, digits, '.', '-', '_'.
 * @param {Date|number|string} when  A Date, ms since the epoch, or a date string.
 * @param {{args?: string[], wake?: boolean}} [options]
 * @returns {Promise<ScheduledLaunch>} Rejects with `code` 'EACCES' (refused),
 *   'EINVAL' (bad id, unreadable or past time) or 'EIO' (the OS refused; the
 *   message says why).
 * @example
 *   // An alarm at 7:30 tomorrow.
 *   const t = new Date(); t.setDate(t.getDate() + 1); t.setHours(7, 30, 0, 0);
 *   await bro.app.schedule('alarm-3', t, { args: ['--ring', 'alarm-3'], wake: true });
 *   // ... and on that launch:
 *   if (bro.app.scheduledLaunch) ring(bro.app.scheduledLaunch.args[1]);
 */
bro.app.schedule = function(id, when, options) {};

/**
 * Cancel a pending launch of this app.
 * @param {string} id
 * @returns {boolean} Whether there was one.
 */
bro.app.unschedule = function(id) {};

/**
 * This app's pending launches, soonest first. One removed with the OS's own
 * tools is gone from it too.
 * @returns {ScheduledLaunch[]}
 */
bro.app.scheduled = function() {};

/**
 * The scheduled launch that started this run, or null.
 * @readonly
 * @type {ScheduledLaunch|null}
 */
bro.app.scheduledLaunch;

/**
 * Have the OS start this app when the person signs in, or no longer. With
 * `hidden` such a run keeps its window hidden until bro.window.show(), for an
 * app that waits in the tray (bro.window.setTray). The entry names the app's
 * executable (its launcher when it updates itself), else `bro <folder>`, so
 * moving the app breaks it. On Windows it is in the list that Task Manager and
 * Settings show, on Linux in ~/.config/autostart, on macOS a launch agent.
 * Turning it on needs the `schedule` capability; only the app's top-level page
 * may. Headless, and under `BRO_APP_HOME`, it is remembered for the run and
 * the OS is told nothing. Throws when refused, or when the OS does not take it.
 *
 * @param {boolean} on
 * @param {{hidden?: boolean}} [options]
 * @example
 *   box.checked = bro.app.opensAtLogin;
 *   box.onchange = () => bro.app.setOpenAtLogin(box.checked, { hidden: true });
 */
bro.app.setOpenAtLogin = function(on, options) {};

/**
 * Whether the OS will start this app at sign-in: false too when the person
 * switched it off with the OS's own tools.
 * @readonly
 * @type {boolean}
 */
bro.app.opensAtLogin;

/**
 * Whether that is how this run was started.
 * @readonly
 * @type {boolean}
 */
bro.app.openedAtLogin;

/**
 * @typedef {Object} AppUpdateStatus
 * @property {'none'|'idle'|'checking'|'downloading'|'current'|'ready'|'failed'} state
 *   'none': this copy does not update itself (`error` says why, when it was
 *   meant to). 'idle': has not looked yet. 'current': nothing newer. 'ready': a
 *   newer version is here and starts the next time. 'failed': `error` says
 *   why; it looks again later.
 * @property {number} number This version's number (0 with state 'none').
 * @property {number} newNumber The newer version's, 0 without one.
 * @property {string} newVersion Its bro.json's `version`, while known.
 * @property {number} done Bytes fetched of `total`.
 * @property {number} total
 * @property {string} error
 */

/**
 * The app updating itself (docs/apps.md, "Updates"). bro does all of it for an
 * app bundled with an `update` in its bro.json; these calls are for one that
 * wants to show it. No capability is needed.
 * @namespace
 */
bro.app.update = {};

/** @returns {AppUpdateStatus} */
bro.app.update.status = function() {};

/**
 * Look for a newer version now, and fetch it if there is one. bro does so by
 * itself a few seconds after the first frame and every six hours. False when
 * this copy does not update itself.
 * @returns {boolean}
 */
bro.app.update.check = function() {};

/**
 * End the app as bro.quit() does and start it again through its launcher, with
 * the same arguments: the version that is ready, if one is. False, and the app
 * goes on, when it was not started by a launcher.
 * @returns {boolean}
 * @example
 *   bro.app.update.onchange = () => { button.hidden = bro.app.update.status().state !== 'ready'; };
 *   button.onclick = () => bro.app.update.restart();
 */
bro.app.update.restart = function() {};

/** Called when status() has changed. @type {?function(): void} */
bro.app.update.onchange;

/**
 * Other apps that this one keeps for a person, as a shelf does: signed versions
 * fetched into a folder, with nothing told to the system. What is served is
 * what `bro --publish-update` writes, usually of a bundle without the engine
 * (scripts/bundle-app.sh --no-engine). Not in a child compartment.
 * @namespace
 */
bro.app.versions = {};

/**
 * Bring the newest version into `<dir>/versions/<number>` and make it the
 * current one; when it is that already, only the list is fetched. The files it
 * shares with the version before are taken from there, a download cut off is
 * taken up again by the next call, and the version before is kept. Rejects,
 * with what is there unchanged, when the server cannot be reached, or the list
 * is not signed by `key` or is another app's. Needs `net`, and `files` for a
 * folder that is not the app's own.
 * @param {string} dir The app's own folder of versions, a whole path.
 * @param {{url: string, key: string, app: string, onProgress?: function({done: number, total: number}): void}} from
 *   Where it is served, the public key `bro --update-key` printed, and its id.
 * @returns {Promise<{number: number, version: string, path: string, changed: boolean}>}
 * @example
 *   const { path } = await bro.app.versions.fetch(bro.app.dataDir + '/apps/notes',
 *       { url: 'https://example.org/apps/notes/', key, app: 'notes' });
 */
bro.app.versions.fetch = function(dir, from) {};

/**
 * The version that is there now, without the network; null without one.
 * @param {string} dir
 * @returns {?{number: number, path: string}}
 */
bro.app.versions.current = function(dir) {};
