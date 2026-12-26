# The Chrome DevTools Protocol

`bro --remote-debugging-port=N <app>` serves the Chrome DevTools Protocol (CDP), so Puppeteer, Playwright and other CDP clients can drive a bro app: find elements, click, type, take screenshots, read the console, watch and answer requests, and evaluate code.

```bash
bro --remote-debugging-port=9222 ../broworkshop/demos/dom-lab
bro-headless ../broworkshop/demos/dom-lab --remote-debugging-port=0
```

bro prints `DevTools listening on ws://127.0.0.1:<port>/devtools/browser/<id>` to stderr. Port 0 picks a free port. `bro-headless` given a port and no script runs the page in real time until it is closed.

```js
const browser = await puppeteer.connect({ browserURL: 'http://127.0.0.1:9222', defaultViewport: null });
const [page] = await browser.pages();

const browser = await chromium.connectOverCDP('http://127.0.0.1:9222');
const page = browser.contexts()[0].pages()[0];
```

### Started by the client

`bro-headless` can also stand in for the browser a client starts itself. Name the app with `--app=<dir>`, or start the client in the app's folder:

```js
const browser = await chromium.launch({ executablePath: '/path/to/bro-headless', args: ['--app=../my-app'] });
const page = await browser.newPage();
await page.goto('bro://app/');
```

Playwright talks to it over file descriptors 3 and 4 (`--remote-debugging-pipe`), with no socket open. When the client goes, so does the app. With either debugging option, `bro-headless` takes `--window-size=W,H`, and ignores Chrome's other options and any it does not know. `--grant=net` gives the app a permission for the run, as `--grant net` does.

In a test suite, set `launchOptions` to the same and `baseURL` to `bro://app/`. Tests that go to an `http:` address do not run: bro shows the app's folder, not a server's pages.

## Who may connect

The endpoint is off unless the option is given. It listens on 127.0.0.1 only, refuses a request whose `Host` is not `localhost`, `127.0.0.1` or `[::1]`, and refuses any with a web `Origin` (Chrome's own `devtools://devtools` is let in). There is no password: a program running on this machine can connect, and what it evaluates runs with the app's permissions.

| Path | What it is |
|---|---|
| `/json/version` | The version and the browser's WebSocket |
| `/json/list`, `/json` | The pages and their WebSockets |
| `/devtools/browser/<id>` | The browser, whose sessions are flattened |
| `/devtools/page/<id>` | A page |

## How it runs

Sockets have a thread of their own. Every method runs on the page thread between frames, one after another. While a page loads, messages wait until its document is complete.

There is one browser. The app's page is a tab with one page in it, and so is each secondary window, whether the app opened it (`window.open`, `bro.window.open`) or a client did (`Target.createTarget`, with `about:blank`, a `data:` URL or a page of the app). A page's `<iframe>`s and `<appview>`s are its frames, each with its own execution context. System panels are not listed.

A client can make browser contexts (`Target.createBrowserContext`, Playwright's `browser.newContext()`). The pages it opens in one are secondary windows whose cookies, `localStorage` and `sessionStorage` are neither the app's nor another context's. They are kept in a temporary folder, which goes with the context.

## What is there

| Domain | Methods and events |
|---|---|
| Browser, Target | Version, window bounds, close, the geolocation permission; targets, attaching, auto-attach, discovery, browser contexts |
| Page | Frame tree, lifecycle events, navigate, reload, history, setting the document's content, new-document scripts, isolated worlds, layout metrics, screenshots (png, jpeg; clips; the whole page), screencasts, PDFs, file contents, `alert`, `confirm` and `prompt`, file choosers |
| Runtime | `evaluate` (with top-level `await`), `callFunctionOn`, `getProperties`, previews, object groups, bindings, console calls and exceptions, the last 200 of them replayed on `enable` |
| DOM | Tree, queries, attributes, editing, focus, boxes and quads, search, file inputs, mutation events |
| CSS | Computed, matched, inherited and inline styles, with their places in the sheet and the layers, containers, `@media`, `@supports` and `@scope` around them; keyframes; editing declarations, selectors, conditions and whole sheets; adding rules and sheets; forced pseudo-classes; rule usage |
| Accessibility | Full and partial trees, queries by name and role |
| Input | Mouse, wheel, keys, touch, inserted text, composition, drags (also of files, and with `setInterceptDrags`) |
| Network | Requests of `fetch()` and `XMLHttpRequest` with bodies; the page's documents, scripts, sheets, images, fonts and media once each has loaded; WebSockets and their frames; timing; extra headers; offline, latency and throughput; blocked URLs; searching a body; sending a request again; cookies; loading a resource as the page would |
| Storage, DOMStorage, IndexedDB, CacheStorage | `localStorage` and `sessionStorage` with their events; databases, stores and entries; caches and their responses; usage; clearing by type |
| Fetch | Pausing, continuing, changing, fulfilling and failing `fetch()` and `XMLHttpRequest`, at the request and the response, and the page's documents, scripts, sheets, images, fonts and media, at the request |
| Emulation | Viewport, device scale (headless), media type, `prefers-*` and `forced-colors`, `navigator.userAgent` and `navigator.platform`, geolocation, locale |
| Debugger | Scripts and their text; breakpoints by URL, pattern and place, with conditions and log messages; stepping; ignored scripts; pausing on exceptions; searching a script; the stack, its scopes and `this`; evaluating in a frame and setting its variables |
| Log | Loads that failed, breakpoint conditions that could not be evaluated |
| Performance, Profiler, HeapProfiler | Metrics; a CPU profile; function coverage; garbage collection, heap snapshots |
| Tracing, IO | A trace, as events or as a stream |
| Overlay | Highlighting a node; a grid's lines and gaps; a flex container's items |

A method bro does not have answers CDP's `-32601`, "wasn't found". `enable` and `disable` of a domain Chrome has and bro does not answer `{}`, since clients send them when they connect.

## Debugging

A script can be stopped when it was compiled while a client had `Debugger` enabled, so enable it and then reload the page. Such a page runs slower, and without its code cache and ahead-of-time modules, until it is loaded again with no debugger. Only the page's thread stops; workers run on.

A page's classic scripts are compiled as one. Each is listed as its own script, with its file's text, and so is the whole.

While the page is paused:

- Reading goes on: `Debugger`, `Runtime`, `CSS` and the `get` and `query` methods answer. Input, screenshots, emulation and editing the DOM wait until it resumes.
- `Runtime.evaluate` sees the names of the outermost paused frame.
- `Page.reload` and `Page.navigate` resume it first.
- A client that disconnects lets it go.

## Dialogs

While a client has `Page` enabled, `alert()`, `confirm()` and `prompt()` open no window: the page waits for `Page.handleJavaScriptDialog`. If every such client disconnects, the dialog is dismissed.

## Where it differs from Chrome

- **Isolated worlds share the page's globals.** Each has its own context id, but a page can see and change what a client puts on `globalThis` there.
- **Navigation stays in the app.** `Page.navigate` takes `bro://app/...` URLs and `file:` URLs in the app's folder, which show as `bro://app/...`. An `http:` URL, or a file outside the folder, answers with `errorText`. A page in a secondary window also takes `about:blank` and `data:` URLs; what a `data:` page runs has the app's permissions, and it is of the app's origin.
- **`Page.setDocumentContent` keeps the page's globals and timers**, as `document.open()` does. The listeners on the window and the document go.
- **`nodeId` and `backendNodeId` are the same number**, and a node keeps it until its document goes.
- **What the engine loads for the page is intercepted at the request alone.** It can go on, go to another `url` (http, or a file of the app), be fulfilled or fail; other changes to the request are ignored, and a redirect is refused. While a document, script or sheet waits, only methods that do not touch the page are answered (`Fetch`, `IO`, most of `Browser` and `Target`, and reading cookies). A module's own `import`s are not intercepted, nor is a page whose file does not exist. An image or media load goes on unasked when the page thread has been busy for five seconds.
- **A WebSocket has events when it was opened while a client had `Network` enabled.** Their handshake headers name the subprotocols alone.
- **Exceptions carry no stack or position**: a description is the error's name and message.
- **A CPU profile's samples are grouped by function**, not in the order they were taken. Its tree and times are right; its timeline is not.
- **A screenshot of the whole page scrolls it** a view at a time, so a fixed element appears in each part.
- **A changed user agent is what the page reads**, not what its requests send.
- **CPU throttling, time zone, vision deficiency and disabling scripts** answer an error unless what is asked for changes nothing.
- **A locale is every page's**: the process formats in one language.
- **Only `fetch()` and `XMLHttpRequest` are slowed.** What the engine loads itself comes as fast as it is read. `Network.setBlockedURLs` keeps out both, but no document.
- **A response's timing has no phases of connecting** (-1 in each): they are part of the wait for its headers.
- **The rules an element matches are found by the endpoint, not taken from the engine.** A container query's `style()` and `scroll-state()` conditions, and size features it does not know, count as true.
- **Rule usage is what matches when it is asked**, with states such as `:hover` left out of account, not what matched at some time before.
- **A sheet another one imports cannot be edited.**
- **IndexedDB and CacheStorage have no events** when their contents change.
- **`Debugger.restartFrame` answers an error**, and an asynchronous stack is there for functions that `await` one another, not for timers, events or `then`.
- **`navigator.geolocation` is there only while a client gives a place**, and geolocation is the only permission a client can grant. The others are what the app was granted; asking for them answers `{}` and changes nothing.
- **Touch emulation changes nothing the page can read**: `navigator.maxTouchPoints` stays 0. Touches are delivered either way.
- **Modifiers come from key events.** A mouse event's `modifiers` are not read; hold the key with `Input.dispatchKeyEvent`.
- **The product is `Chrome/140.0.0.0`**, since clients read a Chrome version from it. The user agent also says `bro`.
- **Columns count UTF-8 bytes** in the debugger, which differs from Chrome after a character outside ASCII.
- **An expression with `throwOnSideEffect` answers an error**, since bro cannot tell. DevTools' console shows no preview while one types.
- **Precise coverage says whether a function ran**, not how often, and never by block. It covers what was compiled while a client had it on or had `Debugger` enabled, so start it and then reload. A page's classic scripts are counted as the one script they are compiled as.
- **A trace is bro's own profile** as Chrome trace events (sampled calls and the parts of the frame), whatever categories were asked for.
- **A heap snapshot's captured variables have no names**, and an object's storage (slots past the first few, an array's elements, a Map's entries) is a node of its own, behind an internal edge named `storage`. An object has the same id in later snapshots of the run, unless it is freed and another takes its place.
- **Cookies are the app's own**, of the domain `app`, or a browser context's. One for another site, or an HttpOnly one, is refused, and requests carry none.
- **`Page.printToPDF` prints every page at scale 1, backgrounds included.** Page ranges, another scale, and header and footer templates answer an error; `@page` margin boxes make headers and footers.
- **A screencast sends a frame when the picture has changed**, 20 a second at most, and waits once two are unacknowledged.
- **There are no downloads.**
- **IndexedDB and service workers are shared by every browser context**, and a context cannot have a proxy.

### Pages in secondary windows

- Such a page is as big as its window and does not scroll as a whole, so its screenshots show the window. `Emulation.setDeviceMetricsOverride` changes the window's size, not its scale.
- Touches, drag events, screencasts and the accessibility tree are the app's own window's. Asked for in another, they answer an error.
- The scripts, sheets, images, fonts and media the engine loads for it are told of, and intercepted, under the app's page. Its document and its own `fetch()` are told of under it.
- Closing one closes its window. Closing the app's page, or `Browser.close`, ends the app. Loading the app's page again closes the others.

## The code

`src/cdp/`: `cdp_server` is the sockets, `cdp_pipe` the pipe, `cdp_host` the sessions and method table, `cdp_*` a file for each group of domains, and `cdp_agent` with `agent_*_js.cpp` the script in each document's realm that answers for values and nodes. The agent is installed with the realm's globals, only when the option is given. Tests are in `tests/cdp/`.
