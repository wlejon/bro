// =============================================================================
// brokit API Reference
// =============================================================================
//
// brokit provides the standard runtime APIs available to all bro JS contexts.
// APIs fall into two categories:
//
//   Node-compatible modules, available via require():
//     const fs = require('fs');           // or require('node:fs')
//     const path = require('path');       // or require('node:path')
//     const os = require('os');           // or require('node:os')
//     const cp = require('child_process'); // or require('node:child_process')
//     const net = require('net');         // raw TCP client + server
//     const dgram = require('dgram');     // raw UDP sockets
//     const http = require('http');       // HTTP/1.1 server + client (llhttp)
//     const zlib = require('zlib');       // gzip, zlib, DEFLATE, Brotli, Zstandard
//     const sqlite = require('sqlite');   // SQLite DatabaseSync (node:sqlite)
//     const events = require('events');   // EventEmitter
//     const util = require('util');       // format, inspect, promisify, types, ...
//     const url = require('url');         // URL, URLSearchParams, fileURLToPath, ...
//     const buffer = require('buffer');   // Buffer
//     const crypto = require('crypto');   // createHash, createHmac, randomBytes, ...; webcrypto, subtle
//     const download = require('download'); // brokit's own: a URL to a file on a native thread
//   and the rest of Node's, each loaded when first required: assert,
//   async_hooks, cluster, console, constants, diagnostics_channel, dns, http2,
//   https, module, perf_hooks, process, punycode, querystring, readline, stream,
//   string_decoder, test, timers, tls, tty, v8, vm, worker_threads, and
//   assert/strict, dns/promises, fs/promises, path/posix, path/win32,
//   readline/promises, stream/promises, stream/consumers, stream/web,
//   timers/promises, util/types. They are as Node documents them; brokit's
//   docs/node.md lists what differs. require('better-sqlite3') gives the npm
//   package's API over brokit's SQLite.
//
//   These are not globals, in any kind of script: a page <script>, a
//   headless classic script, a headless ES module script (one with a
//   top-level await), or -e. A bare `fs.readFileSync(...)` without
//   the require line throws "ReferenceError: fs is not defined" in every one
//   of them, so a `try { fs.mkdirSync(dir) } catch {}` swallows a missing
//   require rather than an existing directory. require() is a global in
//   module scripts too. `import fs from 'node:fs'` does not work: bronze
//   resolves no builtin module specifiers, and rejects the script at compile
//   time. The one exception is `os`, which brokit also leaves on globalThis
//   (the same object as require('os')); prefer the require form anyway.
//   tests/brokit/test_node_modules_{classic,module}.js pin all of this.
//
//   Your own files, require() also loads JS and JSON off disk, so an app's JS
//   can be split across files instead of living in one script:
//     const { photoFeats } = require('./photo_feats.js');  // .js optional
//     const config = require('./config.json');             // parsed
//     const shared = require('../lib/shared');             // ../ and absolute too
//
//   Relative paths resolve against the directory of the file that CALLS require
//   (as in Node), so a module can require its own siblings wherever it is loaded
//   from. Each module gets its own require, so one a function of the module
//   makes later (from a timer or an event) still resolves from the module's
//   folder. A page's classic scripts (inline or src) are one program named for
//   the page, so they, and the handlers they leave, resolve against the app's
//   folder (a worker's, against its base); a <script type="module" src> file,
//   against its own folder. Never the working directory, unless the realm has no
//   app (a bare bronze runtime). A module is evaluated once and cached by resolved path: two requires of
//   the same file share one instance, so module-level state is real state. Both
//   `module.exports = {...}` and `exports.foo = ...` work, and the module sees
//   __filename / __dirname. A file that is an ES module gives its namespace
//   (none that uses a top-level await), and require('pkg') looks for a package
//   in node_modules folders on the way up. require.resolve, require.cache and
//   module.parent are Node's; process.version is v22.12.0.
//
//   Web-compatible globals, available on globalThis, matching browser APIs:
//     fetch, URL, URLSearchParams, crypto, WebSocket, WebSocketServer, EventSource,
//     TextEncoder, TextDecoder, ReadableStream, WritableStream,
//     CompressionStream, DecompressionStream,
//     Blob, FormData, AbortController, EventTarget, MessageChannel,
//     TreeWalker, NodeFilter, localStorage, sessionStorage, indexedDB,
//     navigator, console, setTimeout, setInterval, structuredClone,
//     atob, btoa, process, etc.
//
// All APIs are installed by brokit::api::installAll(ctx) before any user JS
// runs. require() maps module names to their __brokit_* globals.
//
// =============================================================================


// =============================================================================
// NODE-COMPATIBLE MODULES (via require)
// =============================================================================

// -----------------------------------------------------------------------------
// fs, require('fs')
// -----------------------------------------------------------------------------

const fs = require('fs');

// ── Sync ──

fs.readFileSync(path, encoding);         // → a string in 'utf-8', 'latin1', 'hex', 'base64', ...; a Buffer without one
fs.readFileSliceSync(path, offset, length); // → a Buffer of up to length bytes from offset
fs.writeFileSync(path, data, encoding);
fs.appendFileSync(path, data, encoding);
fs.statSync(path);                       // → { size, mtimeMs, mode, mtime, isFile(), isDirectory(), isSymbolicLink() }
fs.lstatSync(path);                      // like statSync but does not follow symlinks
fs.statfsSync(path, { bigint });          // → { type, bsize, blocks, bfree, bavail, files, ffree }: the disk a path is on (type, files and ffree are 0 on Windows)
fs.readdirSync(path, options);           // options: { withFileTypes: true } → Dirent[]
fs.existsSync(path);                     // → boolean
fs.mkdirSync(path, options);             // options: { recursive: true }
fs.rmdirSync(path);
fs.rmSync(path, options);               // options: { recursive: true, force: true }
fs.unlinkSync(path);
fs.renameSync(oldPath, newPath);
fs.copyFileSync(src, dest);
fs.cpSync(src, dest, options);           // a file (parents made) or, with { recursive: true }, a tree; force (default true), errorOnExist
fs.chmodSync(path, mode);
fs.realpathSync(path);
fs.utimesSync(path, atime, mtime);       // set access/modify times: a Date or seconds since the epoch (as Node)
fs.lutimesSync(path, atime, mtime);      //   the same on a symlink itself, not its target
fs.truncateSync(path, len);              // cut or zero-extend to len bytes (default 0)
fs.symlinkSync(target, path, type);      // path becomes a link to target; type 'file' | 'dir' | 'junction' (Windows)
fs.readlinkSync(path);                   // → what a symbolic link points to
fs.linkSync(existingPath, newPath);      // newPath becomes a second name of the same file (a hard link)
fs.accessSync(path, mode);               // throws when path cannot be reached so; mode: fs.constants (default F_OK)
fs.opendirSync(path);                    // → Dir: readSync() → Dirent or null at the end, closeSync(), and
                                         //   `for await (const entry of dir)`, which closes it
fs.globSync(patterns, options);          // → string[], the paths that fit a pattern or one of several ('src/**', '*.{png,jpg}');
                                         //   options: { cwd, exclude, withFileTypes }: exclude is patterns or a function that is true
                                         //   for what to leave out; withFileTypes gives Dirents. Relative to cwd, with the system's separator

// ── File descriptors (sync) ──
//
// Read or write part of a file without loading all of it: a tag reader that
// wants a header and a footer, one frame of a large container. Same thread
// rules as the other *Sync calls (fine on a worker; on the page, keep reads
// small). Descriptors are brokit's own small integers (not OS handles),
// valid until closeSync; close every one you open.

fs.openSync(path, flags);                // flags: 'r' (default) | 'r+' | 'w' | 'w+' | 'a' | 'a+' → fd
                                         //   throws ENOENT for a missing file ('r', 'r+'); other flags throw TypeError
fs.readSync(fd, buffer, offset, length, position);
                                         // → bytes read (0 at end of file, fewer than length near it)
                                         //   buffer: a Uint8Array (or any typed array / Buffer); bytes land at
                                         //   buffer[offset .. offset + length). offset defaults to 0, length to
                                         //   buffer.byteLength. position: a byte offset in the file to read
                                         //   from, or null/undefined to continue where the last read stopped.
                                         //   Node's form readSync(fd, buffer, { offset, length, position }) works too.
fs.writeSync(fd, buffer, offset, length, position);
                                         // → bytes written; fd must be opened writable; position as for readSync.
                                         //   offset defaults to 0, length to buffer.byteLength - offset.
                                         //   writeSync(fd, buffer, { offset, length, position }) works too.
fs.writeSync(fd, string, position, encoding);
                                         // → bytes written. encoding: 'utf8' (default), 'latin1'/'binary',
                                         //   'hex', 'base64', 'ascii', 'ucs2'/'utf16le'; position null = where
                                         //   the last write stopped
fs.readvSync(fd, buffers, position);     // readSync into each of an array of buffers in turn → bytes read in all
fs.writevSync(fd, buffers, position);    // writeSync of each in turn → bytes written in all
fs.fsyncSync(fd);                        // flush the fd's writes to the disk (fdatasyncSync: data only);
fs.fdatasyncSync(fd);                    //   EBADF for an fd that is not open. A durable replace is
                                         //   write temp, fsyncSync, closeSync, renameSync
fs.mkdtempSync(prefix);                  // → prefix + six random characters, a new directory (mode 0700)
fs.fstatSync(fd);                      // → { size, isFile(), isDirectory(), isSymbolicLink() } (size only:
                                         //   no times or mode; use statSync(path) for those)
fs.ftruncateSync(fd, len);               // truncateSync on an fd opened writable
fs.futimesSync(fd, atime, mtime);        // utimesSync on an fd
fs.closeSync(fd);                        // EBADF for an fd that is not open
// e.g. the last 128 bytes (an ID3v1 tag) of an MP3:
//   const fd = fs.openSync(file);
//   try {
//       const size = fs.fstatSync(fd).size;
//       const tail = new Uint8Array(128);
//       const n = fs.readSync(fd, tail, 0, 128, Math.max(0, size - 128));
//   } finally { fs.closeSync(fd); }

// ── Async (callback or Promise) ──
//
// Really asynchronous: the I/O runs on brokit's fs threads (a few of them),
// and the callback or promise settles on a later turn, never inside the call.
// A page waiting on a slow disk keeps drawing. Use these, not the *Sync
// forms, anywhere a window is on screen (startup included). Errors are Error
// objects with Node's code / syscall / path. chmod and write are the
// exceptions: they run in place and settle later.

fs.readFile(path, encoding, callback?);  // callback(err, data) or returns Promise
fs.writeFile(path, data, encoding, callback?);
fs.appendFile(path, data, encoding, callback?);
fs.stat(path, callback?);
fs.lstat(path, callback?);
fs.readdir(path, options, callback?);
fs.mkdir(path, options, callback?);
fs.rmdir(path, callback?);
fs.rm(path, options, callback?);
fs.unlink(path, callback?);
fs.rename(oldPath, newPath, callback?);
fs.copyFile(src, dest, callback?);
fs.chmod(path, mode, callback?);
fs.realpath(path, callback?);
fs.write(fd, bufferOrString, ..., callback?);  // the writeSync forms; callback(err, bytesWritten, data)
fs.fsync(fd, callback?);                 // the flush waits on the fs threads
fs.fdatasync(fd, callback?);
fs.mkdtemp(prefix, callback?);           // callback(err, path)
fs.readlink(path, callback?);
fs.link(existingPath, newPath, callback?);
fs.opendir(path, callback?);             // callback(err, dir)
fs.cp(src, dest, options, callback?);    // cpSync's options
fs.glob(patterns, options, callback);    // globSync's options; callback(err, paths)
fs.watchFile(path, options, listener);  // listener(now, before), the file's Stats, when it changes; options.interval ms
fs.unwatchFile(path, listener?);

// ── Streams (Node's, of require('stream')) ──

fs.createReadStream(path, options);      // → Readable; options: { start, end (inclusive), encoding, highWaterMark }
fs.createWriteStream(path, options);     // → Writable; options: { flags: 'w' | 'a' | ..., start, encoding }

// ── Promises ──

fs.promises.readFile(path, encoding);
fs.promises.writeFile(path, data, encoding);
fs.promises.appendFile(path, data, encoding);
fs.promises.stat(path);
fs.promises.lstat(path);
fs.promises.readdir(path, options);
fs.promises.mkdir(path, options);
fs.promises.rmdir(path);
fs.promises.rm(path, options);
fs.promises.unlink(path);
fs.promises.rename(oldPath, newPath);
fs.promises.copyFile(src, dest);
fs.promises.chmod(path, mode);
fs.promises.realpath(path);
fs.promises.access(path);               // resolves or rejects with ENOENT
fs.promises.mkdtemp(prefix);
fs.promises.readlink(path);
fs.promises.link(existingPath, newPath);
fs.promises.opendir(path);              // → Dir
fs.promises.cp(src, dest, options);
fs.promises.glob(patterns, options);    // → async iterator: for await (const path of fs.promises.glob('src/**'))

// ── Constants ──

fs.constants.F_OK;  // 0
fs.constants.R_OK;  // 4
fs.constants.W_OK;  // 2
fs.constants.X_OK;  // 1
fs.constants.COPYFILE_EXCL;          // 1
fs.constants.COPYFILE_FICLONE;       // 2
fs.constants.COPYFILE_FICLONE_FORCE; // 4

// ── Watch (native FSWatcher) ──
//
// Backed by inotify (Linux), FSEvents (macOS) and ReadDirectoryChangesW
// (Windows). Each watcher owns one OS thread that pushes events into a
// lock-free ring; the engine's per-frame tick drains the ring and dispatches
// 'change' / 'error' callbacks on the JS thread.
//
//   const w = fs.watch(path, options?, listener?);
//
//   options: {
//     recursive: boolean,   // include subdirectories (default false)
//     persistent: boolean,  // accepted for Node compat, currently ignored
//   }
//   listener: (eventType, filename) => void
//     eventType: 'rename' (created/deleted/moved) | 'change' (modified)
//     filename:  basename when non-recursive; forward-slash path relative to
//                the watched root when recursive
//
//   w.on('change', (eventType, filename) => ...);
//   w.on('error', (err) => ...);     // err.code === 'EWATCHER'
//   w.on('close', () => ...);
//   w.off(event, listener);
//   w.close();                       // idempotent
//
// Events are coalesced by the OS, not by us, a single editor save may
// produce one or several 'change' events depending on how the editor writes
// (truncate-then-write, atomic-rename, etc).

const watcher = fs.watch('./assets', { recursive: true }, function (event, filename) {
    console.log(event, filename);
});
watcher.on('error', err => console.error('watch error:', err.message));


// -----------------------------------------------------------------------------
// path, require('path')
// -----------------------------------------------------------------------------

const path = require('path');

// join, resolve, normalize, dirname, basename and extname are native (~0.5 us
// a call; a grid of thousands of names can join each one). Both separators
// are read, the platform's own is written; `..` above a relative path is kept.
path.join(...segments);
path.resolve(...segments);
path.normalize(p);
path.isAbsolute(p);
path.dirname(p);
path.basename(p, ext?);
path.extname(p);
path.parse(p);           // → { root, dir, base, ext, name }
path.format(obj);        // inverse of parse
path.sep;                // '\\' on Windows, '/' on Linux
path.delimiter;          // ';' on Windows, ':' on Linux


// -----------------------------------------------------------------------------
// os, require('os')
// -----------------------------------------------------------------------------

const os = require('os');

os.platform();           // → 'win32' | 'linux' | 'darwin'
os.arch();               // → 'x64' | 'arm64' | ...
os.homedir();            // → home directory path
os.userInfo();           // → { uid, gid, username, homedir, shell } (Node's shape;
                         //   shell is the passwd login shell, null on Windows)
os.tmpdir();             // → temp directory path
os.hostname();           // → machine hostname
os.EOL;                  // '\r\n' on Windows, '\n' on Linux

// System information, in Node's shapes.
os.cpus();               // → [{ model, speed (MHz), times: { user, nice, sys, idle, irq } (ms) }],
                         //   one per logical processor
os.availableParallelism(); // → number of logical processors
os.totalmem();           // → bytes of physical memory
os.freemem();            // → bytes available (MemAvailable on Linux)
os.uptime();             // → seconds since boot
os.loadavg();            // → [1, 5, 15 minute load]; [0, 0, 0] on Windows, as Node
os.networkInterfaces();  // → { name: [{ address, netmask, family: 'IPv4'|'IPv6', mac,
                         //   internal, cidr, scopeid (IPv6) }] }, interfaces that are up
os.release();            // → kernel version: '10.0.26100', '6.8.0-45-generic', '24.1.0'
os.version();            // → 'Windows 11 Pro', '#47-Ubuntu SMP ...', 'Darwin Kernel Version ...'
os.machine();            // → 'x86_64' | 'arm64' | 'aarch64' | ...
os.endianness();         // → 'LE'
os.constants.signals;    // → { SIGHUP: 1, SIGINT: 2, SIGKILL: 9, SIGTERM: 15, ... }
os.constants.errno;      // → { ENOENT: 2, EACCES: 13, ... }
os.constants.priority;   // → { PRIORITY_LOW: 19, PRIORITY_NORMAL: 0, PRIORITY_HIGH: -14, ... }
os.getPriority();        // → this process's priority, -20 (highest) to 19
os.setPriority(priority); //  sets it; another process's cannot be read or set
os.devNull;              // '\\\\.\\nul' on Windows, '/dev/null' elsewhere


// -----------------------------------------------------------------------------
// child_process, require('child_process')
// -----------------------------------------------------------------------------

const cp = require('child_process');

cp.execSync(command, options?);                    // → stdout string. Throws on non-zero exit. BLOCKS
cp.exec(command, options?, callback?);             // callback(err, stdout, stderr) and the ChildProcess returned, or
                                                   // without one Promise<{ stdout, stderr }> with it as .child
                                                   // strings; options.encoding 'buffer' (or null) gives Buffers
cp.execFileSync(file, args?, options?);            // like execSync but takes file + args array. BLOCKS
cp.execFile(file, args?, options?, callback?);     // async version of execFileSync
cp.spawnSync(command, args?, options?);            // → { stdout, stderr, status, signal, error }. BLOCKS. A program
                                                   // that is not there: error.code 'ENOENT'. options.input: text or bytes
cp.spawn(file, args?, options?);                   // → ChildProcess (non-blocking, see below)
cp.fork(script, args?, options?);                  // → ChildProcess running options.execPath (process.execPath) with the script:
                                                   // .send(value) and .on('message'), process.send and process.on('message') in it

// ── Which of these involves a shell (it matters) ──
//
// COMMAND STRING → a shell parses it:   exec, execSync
//   `&`, `|`, `>`, and builtins all work, and quoting is yours to get right.
//   Never paste a user-supplied value into one of these strings.
//
// FILE + ARGV ARRAY → no shell at all:  execFile, execFileSync, spawn, spawnSync
//   Entries are passed to the child verbatim, so a path holding `&`, `(`, `)`,
//   `^` or a quote arrives intact and cannot be executed as syntax. This is the
//   form to use for anything the user chose - a media filename like
//   `mix & master (final).mov` is ordinary, and only this form survives it.
//   Pass `{ shell: true }` to spawn/spawnSync if you deliberately want the
//   shell back (builtins, redirects).
//
// Only the *Sync calls block. exec and execFile run on top of spawn, so the
// frame loop keeps running while the child works - safe to await from a UI.

// ── cp.spawn: long-running children ──
//
// options: { cwd, env, stdio, encoding, highWaterMark, stdoutFile, stderrFile, detached,
//            shell, timeout, killSignal, signal (an AbortSignal) }
//   A child ends with the app: when bro exits, however it exits (quit,
//   crash, killed), its children and their descendants are killed (Windows:
//   a kill-on-close job object; Linux: PR_SET_PDEATHSIG; macOS: not yet).
//   This diverges from Node, where children outlive the parent.
//   detached      true: the child outlives the app (own process group /
//                 session; leaves the app's job). For launching other apps.
//   stdio         'pipe', the default as in Node: stream the output and write
//                 stdin. A child that reads its stdin waits for .stdin.end().
//                 'ignore' opens no pipes: give it to a child that outlives the
//                 app, or whose output is of no use. Node's array form ([stdin, stdout, stderr]) says it for each:
//                 'pipe', 'ignore' (that stream is null), 'inherit' (printed as
//                 this process's own output), a file descriptor or a stream.
//   encoding      with stdio:'pipe', 'utf8' delivers decoded strings (UTF-8
//                 safe across chunk boundaries). Default is binary: Buffers
//                 (Uint8Arrays, which is what raw pixel/audio streams need,
//                 whose toString() is the text), as in Node.
//   highWaterMark per-stream buffer cap, default 8 MB. When full the reader
//                 stops and the child blocks in write() - real backpressure,
//                 which a paused stdout or a slow pipe() brings about too. What
//                 nobody reads at all is dropped once a stream is full. A single
//                 read never overshoots it, so a very small value also caps
//                 read size and costs throughput: for raw video, size it to a
//                 few frames (w*h*4 bytes each) rather than leaving the
//                 default. Measured headroom is multiple GB/s, well clear of
//                 the ~237 MB/s a 1080p30 RGBA feed needs.
//   env           REPLACES the child environment (Node semantics).
//   stdoutFile /  redirect output to files instead (truncate on open; same
//   stderrFile    path for both = combined log). stdio is then 'ignore' unless
//                 given; with an explicit stdio:'pipe' the files are not written.
//
// ChildProcess, an EventEmitter:
//   .pid .killed .exitCode .signal .signalCode .spawnfile .spawnargs
//   .kill(signal?)                       // 'SIGTERM' default, 'SIGKILL' to force; 0 asks whether it runs
//   .ref() / .unref()                    // whether it keeps a bare script waiting
//   .on('spawn', () => {})
//   .on('error', (err) => {})            // it could not be started (code 'ENOENT', 'EACCES'), was aborted, or
//                                        // lost its permission. A start that is refused throws from spawn()
//   .on('exit',  (code, signal) => {})   // process is gone
//   .on('close', (code, signal) => {})   // gone AND both pipes drained to EOF
//   with stdio:'pipe', Node's streams (pipe(), pipeline(), for await):
//   .stdout / .stderr   Readable: .on('data', chunk) / .on('end') / .setEncoding(enc)
//   .stdin              Writable, but .write(stringOrBytes) → bytes written, or -1; .end() sends EOF
//
// Every byte the child wrote is delivered before 'close' fires. Polling adapts:
// ~4 ms while bytes flow, 25 ms idle piped, 100 ms unpiped.

// Live progress from a long-running tool:
const enc = cp.spawn('ffmpeg', ['-i', 'in.mov', '-progress', 'pipe:1', 'out.mp4'],
                     { stdio: 'pipe', encoding: 'utf8' });
let tail = '';
enc.stdout.on('data', (chunk) => {
    tail += chunk;
    const lines = tail.split('\n');
    tail = lines.pop();                    // keep the partial line for next chunk
    for (const line of lines) {
        const [k, v] = line.split('=');
        if (k === 'frame') updateProgressBar(Number(v));
    }
});
enc.on('close', (code) => { if (code !== 0) showError(); });
// enc.kill() to cancel.

// Binary out (raw frames), and stdin in:
const dec = cp.spawn('ffmpeg', ['-i', 'clip.mp4', '-f', 'rawvideo',
                                '-pix_fmt', 'rgba', 'pipe:1'], { stdio: 'pipe' });
dec.stdout.on('data', (bytes) => { /* bytes is a Buffer (a Uint8Array) */ });
dec.stdin.end();                           // EOF - tools reading pipe:0 need this


// -----------------------------------------------------------------------------
// net, require('net'), raw TCP client + server
// -----------------------------------------------------------------------------
//
// SECURITY: server.listen() binds 127.0.0.1 (loopback) unless a host is given
// explicitly. A listener is a real port on the user's machine. Pass
// '0.0.0.0', '::' (IPv6 and IPv4 both) or an interface address only when you
// mean to expose it.
//
// Notes:
//   - A socket is a Duplex of require('stream'): write() → false when what waits
//     is much, 'drain' when it has gone; pipe(), pipeline(), for await.
//   - allowHalfOpen is false unless given, as in Node: a received FIN auto-ends
//     the write side once pending data flushes.
//   - DNS in connect() resolves synchronously (instant for IPs/localhost; a
//     remote hostname blocks the JS thread for the lookup), unless the options
//     have a `lookup`. Each address of a name is tried, 250 ms apart.
//   - Sockets are pumped from the engine frame loop (headless: advanceTime).

const net = require('net');

// ── Server ──
const server = net.createServer((socket) => { /* per-connection */ });
server.listen(port, host?, cb?);   // port 0 → ephemeral; host default 127.0.0.1
server.address();                  // → { address, port, family } (real port after listen)
server.close(cb?);                 // stops accepting; existing sockets live on, and 'close' comes after the last
server.on('listening' | 'connection' | 'close' | 'error', fn);

// ── Client / socket ──
const sock = net.connect(port, host?, cb?);  // also net.createConnection; host default 127.0.0.1
sock.write(data);                  // string (UTF-8) | Buffer | TypedArray → whether to go on writing at once
sock.end(data?, cb?);              // flush, then FIN (graceful close)
sock.destroy();                    // immediate teardown
sock.address();                    // → { address, port, family }
sock.remoteAddress; sock.remotePort; sock.localAddress; sock.localPort;
sock.bytesRead; sock.bytesWritten;
sock.readyState;                   // 'opening' | 'open' | 'closed'
sock.on('connect', fn);            // connected (also 'ready')
sock.on('data', (chunk) => {});    // chunk: Buffer (a Uint8Array subclass)
sock.on('end', fn);                // peer sent FIN
sock.on('close', (hadError) => {});// always last
sock.on('error', (err) => {});     // followed by close(true)
sock.setTimeout(ms, fn?);          // 'timeout' after so long with nothing sent or received
sock.pause(); sock.resume();
sock.ref(); sock.unref();          // whether it keeps a bare script waiting
// Small writes always go at once: setNoDelay and setKeepAlive change nothing.

net.isIP(s);                       // → 4 | 6 | 0
net.isIPv4(s); net.isIPv6(s);      // → boolean

// Example: loopback echo
const srv = net.createServer((s) => s.on('data', (c) => s.write(c)));
srv.listen(0);
const c = net.connect(srv.address().port, '127.0.0.1', () => c.write('hi'));
c.on('data', (chunk) => { c.end(); srv.close(); });


// -----------------------------------------------------------------------------
// dgram, require('dgram'), raw UDP sockets
// -----------------------------------------------------------------------------
//
// SECURITY: bind() defaults to 127.0.0.1 (::1 for udp6) unless a host is
// given explicitly, pass '0.0.0.0' to receive from the network.
//
// v1 notes:
//   - 'udp4' and 'udp6' both work (same code path, AF_INET / AF_INET6).
//   - Broadcast is opt-in via setBroadcast(true).
//   - addMembership, setTTL, connect and the buffer sizes are Node's. To hear
//     a multicast group from the network, bind to '0.0.0.0' or '::' first.
//   - send() is fire-and-forget: a full kernel buffer drops the datagram
//     (faithful UDP); the callback reports only local errors.

const dgram = require('dgram');

const udp = dgram.createSocket('udp4');       // or 'udp6', or { type: 'udp4' }
udp.bind(port?, host?, cb?);                  // port 0/omitted → ephemeral; emits 'listening'
udp.send(data, port, host?, cb?);             // data: string | ArrayBuffer | TypedArray;
                                              // host default 127.0.0.1 (::1 for udp6)
udp.close(cb?);
udp.address();                                // → { address, port, family }
udp.setBroadcast(flag);
udp.on('message', (msg, rinfo) => {});        // msg: Buffer; rinfo: { address, family, port, size }
udp.on('listening' | 'close' | 'error', fn);

// Example: loopback round trip
const rx = dgram.createSocket('udp4');
rx.on('message', (msg, rinfo) => rx.close());
rx.bind(0);
const tx = dgram.createSocket('udp4');
tx.send('hello', rx.address().port);          // → rx 'message' fires


// -----------------------------------------------------------------------------
// http, require('http'), HTTP/1.1 server + client (llhttp over net)
// -----------------------------------------------------------------------------
//
// SECURITY: server.listen() binds 127.0.0.1 unless a host is passed explicitly;
// pass '0.0.0.0' (or '::', or an interface IP) to expose a LAN service.

const http = require('http');

const httpSrv = http.createServer((req, res) => {
    // req: IncomingMessage (method, url, headers, rawHeaders, httpVersion,
    //      setEncoding('utf8'), 'data' / 'end' / 'close' events)
    // res: ServerResponse (statusCode, setHeader, getHeader, writeHead,
    //      write, end, flushHeaders)
    res.writeHead(200, { 'Content-Type': 'application/json' });
    res.end(JSON.stringify({ ok: true, path: req.url }));
});
httpSrv.on('upgrade', (req, socket, head) => { /* protocol upgrade handoff */ });
httpSrv.listen(0, '127.0.0.1');

http.get('http://127.0.0.1:' + httpSrv.address().port + '/test', (res) => {
    res.setEncoding('utf8');
    res.on('data', (chunk) => {});
    res.on('end', () => httpSrv.close());
});
// res.pipe(writable, { end: true }) writes the body to anything with write() and end().
// As in Node a Content-Encoding is left on the body, unless the request has
// `decompress: true` (brokit's own option): then gzip, deflate, br and zstd are
// asked for (or what the request's Accept-Encoding says) and taken off as the
// body comes. A damaged body is an 'error' on res, and no 'end'.
http.get({ hostname: '127.0.0.1', port: 8080, path: '/big.json', decompress: true }, (res) => {});


// -----------------------------------------------------------------------------
// zlib, require('zlib') / require('node:zlib'), Node's compression module
// -----------------------------------------------------------------------------
// Each of gzip/gunzip, deflate/inflate, deflateRaw/inflateRaw, unzip,
// brotliCompress/brotliDecompress and zstdCompress/zstdDecompress comes as
// nameSync(data, options) → Buffer, name(data, options, (err, buffer) => {})
// and a stream, createName(options). Callbacks and streams do their work on the
// calling thread. Not there: DEFLATE's preset dictionaries (`dictionary` is
// Zstandard's only); its windowBits, memLevel and strategy are checked and
// change nothing.

const zlib = require('zlib');

zlib.gunzipSync(zlib.gzipSync('text', { level: 9 })).toString();
zlib.brotliCompressSync(bytes, { params: { [zlib.constants.BROTLI_PARAM_QUALITY]: 5 } });   // 0 to 11 (11)
zlib.zstdCompressSync(bytes, { params: { [zlib.constants.ZSTD_c_compressionLevel]: 10 } }); // 1 to 22 (3)
zlib.brotliDecompressSync(packed, { maxOutputLength: 1 << 20 });   // more than that throws ERR_BUFFER_TOO_LARGE
const gz = zlib.createGzip();
gz.on('data', (piece) => {});                // also 'end', 'error', pipe(), for await
gz.write('part'); gz.flush(); gz.end();
zlib.crc32('text');                          // → number; crc32(more, before) goes on
// Damaged data: err.code 'Z_DATA_ERROR'; data cut short: 'Z_BUF_ERROR'.


// -----------------------------------------------------------------------------
// sqlite, require('sqlite') / require('node:sqlite'), synchronous SQLite 3
// -----------------------------------------------------------------------------

const { DatabaseSync } = require('sqlite');

const db = new DatabaseSync(':memory:');      // or a file path
db.exec('PRAGMA journal_mode = WAL; CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT);');
const ins = db.prepare('INSERT INTO items (name) VALUES (?)');
ins.run('alpha');                             // → { changes: 1, lastInsertRowid: 1 }
const row = db.prepare('SELECT * FROM items WHERE id = ?').get(1);
const all = db.prepare('SELECT * FROM items').all();
const tx = db.transaction((names) => { for (const n of names) ins.run(n); });
tx(['beta', 'gamma']);                        // undone when it throws; brokit's own, as Node has none
for (const item of db.prepare('SELECT * FROM items').iterate()) { /* a row at a time */ }
db.prepare('SELECT * FROM items WHERE name = $name').get({ name: 'beta' });
db.function('shout', (s) => s.toUpperCase()); // SELECT shout(name) ...; aggregates: db.aggregate(name, { start, step, result })
db.close();
// A failure throws: err.code 'ERR_SQLITE_ERROR', err.errcode SQLite's number.
// An integer past 2^53 throws ERR_OUT_OF_RANGE: read it with
// db.prepare(sql, { readBigInts: true }). Blobs are Uint8Arrays.


// -----------------------------------------------------------------------------
// crypto, require('crypto') / require('node:crypto'), Node's crypto module
// -----------------------------------------------------------------------------
// Hashing is native and incremental: update() hashes each piece as it is
// given, so a multi-gigabyte file can be hashed a chunk at a time without
// holding it whole (crypto.subtle.digest takes one buffer). Algorithms: md5,
// sha1, sha256, sha384, sha512 (any case; 'SHA-256' too). The module carries
// the web crypto global as `webcrypto` and its `subtle`.

const nodeCrypto = require('crypto');

nodeCrypto.createHash('sha256').update('abc').digest('hex');   // 'ba7816bf...'
const fileHash = nodeCrypto.createHash('sha256');
fileHash.update(chunk1);                     // string (utf8, or name the encoding:
fileHash.update('6869', 'hex');              //   hex, base64, base64url, latin1, ascii, utf16le),
fileHash.copy();                             //   Buffer, TypedArray, DataView, ArrayBuffer
fileHash.digest();                           // → Buffer; or digest('hex' | 'base64' | 'base64url' | 'latin1')
// update() or digest() after digest() throws, code 'ERR_CRYPTO_HASH_FINALIZED'.
nodeCrypto.createHmac('sha256', key).update(data).digest('hex');
nodeCrypto.hash('sha1', data);               // one shot, hex unless an encoding is named
nodeCrypto.getHashes();                      // ['md5', 'sha1', 'sha256', 'sha384', 'sha512']
nodeCrypto.randomBytes(32);                  // → Buffer (randomBytes(n, cb) calls back later)
nodeCrypto.randomUUID();
nodeCrypto.timingSafeEqual(a, b);            // equal-length byte inputs, else RangeError
nodeCrypto.webcrypto === crypto;             // true; nodeCrypto.subtle === crypto.subtle

// Keys: createSecretKey, createPrivateKey, createPublicKey (PEM, DER or JWK, with
// a passphrase), generateKey and generateKeyPair (and ...Sync): KeyObjects, with
// export(). X509Certificate reads a certificate.
const pair = nodeCrypto.generateKeyPairSync('ec', { namedCurve: 'P-256' });
const signature = nodeCrypto.sign('sha256', data, pair.privateKey);   // or createSign
nodeCrypto.verify('sha256', data, pair.publicKey, signature);         // or createVerify
nodeCrypto.publicEncrypt(rsaPublicKey, data);   // OAEP; privateDecrypt reads it
nodeCrypto.diffieHellman({ privateKey, publicKey });                  // or createECDH(curve)

// Ciphers: getCiphers() names them, getCipherInfo(name) describes one.
const cipher = nodeCrypto.createCipheriv('aes-256-gcm', key32, iv12);
const sealed = Buffer.concat([cipher.update(data), cipher.final()]);
const tag = cipher.getAuthTag();                // createDecipheriv: setAuthTag(tag)
nodeCrypto.pbkdf2Sync(password, salt, 600000, 32, 'sha256');
nodeCrypto.hkdfSync('sha256', key, salt, info, 32);
nodeCrypto.randomInt(6);                        // 0 to 5; randomFill(buffer) fills one
// scrypt too, but not on Windows, whose own cryptography has none.


// -----------------------------------------------------------------------------
// download, require('download'), a URL to a file (brokit's own, not Node's)
// -----------------------------------------------------------------------------
// One http(s) URL to one file, on a native thread: the bytes never pass
// through JavaScript, so a page or Worker downloading gigabytes keeps
// running. Available in pages, Workers and bro-server.
//
//   * It writes `<dest>.part` and renames it over `dest` once complete and
//     verified; dest's folder is created. With `resume` (the default) a .part
//     left by an earlier attempt, abort or run is continued with a Range
//     request; a server that ignores the range starts the file over.
//   * A dropped connection, a stall (under 1 byte/s for 60 s), a timeout,
//     408, 429 and 5xx are retried `retries` times (default 4) with a growing
//     pause, each resuming from the bytes on disk. Another 4xx fails at once.
//   * Redirects (up to 10) are followed, and the headers that carry a
//     credential (Authorization, Cookie, Proxy-Authorization) go only to the
//     first URL's scheme, host and port: a redirect to a CDN gets the others.
//   * Every byte is hashed (SHA-256) as it arrives; `sha256` and `size`, when
//     given, are checked against the whole file, and a mismatch deletes it.
//   * The access gate is asked about the URL, each redirect target, and dest
//     (write), as fetch() and fs are.

const download = require('download');        // the function; also require('download').download

const ac = new AbortController();
const got = await download('https://example.com/weights.safetensors', '/models/x/weights.safetensors', {
    headers: { Authorization: `Bearer ${token}` },   // an object, a Headers, or [name, value] pairs
    sha256: expectedHex,                     // optional: a mismatch rejects, code 'integrity'
    size: expectedBytes,                     // optional: a mismatch rejects, code 'integrity'
    resume: true,                            // default
    retries: 4,                              // default; 0 to 20
    signal: ac.signal,                       // abort: rejects with the signal's reason; the .part stays
    onProgress: ({ done, total }) => {},     // about every 50 ms; total is 0 while unknown.
});                                          //   A throw from it stops the download and is its rejection.
// got: { path, bytes, sha256, status, url }   url: the one that answered, after redirects
// A rejection's `code`: 'http' (with `status`), 'network' (retries used up),
// 'integrity', 'io', or ERR_ACCESS_DENIED; a TypeError for a URL that is not
// http(s) or a dest that is not a path.


// -----------------------------------------------------------------------------
// mail, require('mail'), messages and mail servers (brokit's own, not Node's)
// -----------------------------------------------------------------------------
// Also `brokit.mail`. Building, answering and signing in send nothing: only
// send() does. Connections use TLS ('tls'), STARTTLS ('starttls'), or neither
// ('none'); a password goes unencrypted to this machine only, unless
// `allowInsecure`. Sign-in: SCRAM-SHA-256, SCRAM-SHA-1, PLAIN, LOGIN, or an
// access token ({ user, accessToken }; mail.oauth2({...}) refreshes one).

const mail = require('mail');

const message = mail.parse(bytes);           // subject, from, to, date, text, html, reply, attachments, calendars, ...
const built = mail.build({ from: 'Ann <ann@example.com>', to: 'bob@example.com', subject: 'Hi', text: 'Hello',
                           attachments: [{ filename: 'a.txt', content: 'x' }] });   // { bytes, envelope, messageId }
mail.build(mail.reply(message, { from: 'ann@example.com', text: 'Yes.' }));         // { all: true } answers everybody
mail.threads([message]);                     // conversations: [{ message, subject, children }]
mail.splitReply(message.text);               // { reply, signature, quoted }

const auth = { user: 'ann@example.com', pass: appPassword };
const imap = await new mail.ImapClient({ host: 'imap.example.com', auth }).connect();
await imap.folders();                        // [{ path, name, role, selectable, ... }]
await imap.open('INBOX');
const uids = await imap.search({ unseen: true, from: 'bob' });
for await (const m of imap.fetch(uids)) console.log(m.uid, m.envelope.subject);
//   A slow loop holds the server up: at most `buffer` bytes (an option, 1 MiB) wait for it.
await imap.message(uids[0]);                 // whole and parsed; reading marks nothing as read
await imap.setFlags(uids, { add: 'seen' });
await imap.idle({ timeout: 60000 });         // { reason: 'change' | 'timeout' | 'abort' | 'command', changes }
await mail.send({ host: 'smtp.example.com', auth }, built);     // { accepted, rejected, response, messageId }
// Also SmtpClient, Pop3Client, JmapClient, readMbox, appendMbox, Maildir.


// -----------------------------------------------------------------------------
// calendar, require('calendar'), events, invitations and contacts
// -----------------------------------------------------------------------------
// Also `brokit.calendar`.

const calendar = require('calendar');

const event = calendar.event({ summary: 'Tea', start: '2026-03-02T15:00', duration: 'PT1H', zone: 'Europe/Paris', rule: 'FREQ=WEEKLY' });
event.occurrences(new Date(2026, 2, 1), new Date(2026, 3, 1));  // [{ event, start, end, instance, changed }]
String(event);                               // an .ics file; calendar.parse(text).events reads one
calendar.fromMail(message);                  // the invitation a mail carries, or null
// calendar.invite, cancel and reply give options for mail.build; none is sent.

const dav = new calendar.CalDavClient({ url: 'https://dav.example.com/', auth });
const [home] = await dav.calendars();
await dav.events(home, '2026-03-01', '2026-04-01');             // [{ url, etag, events, data }]
await dav.put(home, event);                  // code ERR_DAV_CHANGED when it is there already
// Also CardDavClient, card, parseCards, busy, free.


// =============================================================================
// WEB-COMPATIBLE GLOBALS
// =============================================================================


// -----------------------------------------------------------------------------
// fetch
// -----------------------------------------------------------------------------

fetch(url, options?);    // → Promise<Response>
// options:
//   method, 'GET' | 'POST' | 'PUT' | 'PATCH' | 'DELETE' | ...   (default 'GET')
//   headers, plain object { 'Content-Type': 'application/json', ... } or Headers
//   body, string, ArrayBuffer, or TypedArray (Blob/FormData not yet supported)
//   signal, AbortSignal (aborts an in-flight request with AbortError)
//   mode, credentials, cache, redirect, referrer
// Note: brokit's fetch does NOT implement keepalive or integrity.
// gzip, deflate, br and zstd bodies are asked for and decoded as they stream (at
// most 1 GiB decoded); a damaged one errors the body with a TypeError. Your own
// Accept-Encoding header is sent instead; with a Range header, none is asked for.
// url: http(s), data:, blob:, file:, a path (relative to the app folder, or a
// mount such as /app/...), or the page's own absolute URL `bro://app/<path>`
// (what `new URL(x, location.href)` makes), which reads the app folder's file
// in the page and in its workers. A local path is resolved lexically as a URL
// path is ("cloud.js/../data/r.hrc" reads data/r.hrc), XMLHttpRequest too,
// which reads a file, data: or blob: URL synchronously as well
// (open('GET', url, false)); of http(s) that is an InvalidAccessError.
//
// Response: {
//   ok, status, statusText, url,
//   headers,                  // Headers object (get/has/forEach)
//   body,                     // ReadableStream, pull chunks for streaming
//   bodyUsed,                 // becomes true after text()/json()/arrayBuffer()/blob()
//   text()       → Promise<string>,
//   json()       → Promise<any>,
//   arrayBuffer()→ Promise<ArrayBuffer>,
//   blob()       → Promise<Blob>,
//   clone()      → Response,
// }
// file://, data:, and blob: object URLs are also supported (no network).

// Example, POST JSON
const res = await fetch('https://api.example.com/users', {
  method: 'POST',
  headers: { 'Content-Type': 'application/json' },
  body: JSON.stringify({ name: 'jonny' }),
});
if (!res.ok) throw new Error(res.statusText);
const user = await res.json();

// Example, stream a large response
const r = await fetch('https://example.com/big.bin');
const reader = r.body.getReader();
let total = 0;
while (true) {
  const { value, done } = await reader.read();
  if (done) break;
  total += value.byteLength;
}

// Supporting classes:
new Headers(init?);            // init: object, array of [k,v] pairs, or another Headers
new Request(url, options?);    // same options shape as fetch()
new Response(body?, options?); // options: { status, statusText, headers }


// -----------------------------------------------------------------------------
// URL / URLSearchParams
// -----------------------------------------------------------------------------

new URL(url, base?);
// Properties: href, origin, protocol, host, hostname, port, pathname, search, hash, username, password
// Methods: toString(), toJSON()

new URLSearchParams(init?);
// Methods: get, set, has, delete, append, entries, forEach, keys, values, toString, sort


// -----------------------------------------------------------------------------
// crypto
// -----------------------------------------------------------------------------

crypto.getRandomValues(typedArray);      // fill with random bytes
crypto.randomUUID();                     // → 'xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx'

// ── crypto.subtle ──

crypto.subtle.digest(algorithm, data);                     // → Promise<ArrayBuffer>
crypto.subtle.importKey(format, keyData, algorithm, extractable, usages);
crypto.subtle.generateKey(algorithm, extractable, usages);
crypto.subtle.sign(algorithm, key, data);
crypto.subtle.verify(algorithm, key, signature, data);
crypto.subtle.encrypt(algorithm, key, data);
crypto.subtle.decrypt(algorithm, key, data);
crypto.subtle.exportKey(format, key);
crypto.subtle.deriveBits(algorithm, baseKey, length);      // → Promise<ArrayBuffer>
crypto.subtle.deriveKey(algorithm, baseKey, derivedKeyType, extractable, usages);
crypto.subtle.wrapKey(format, key, wrappingKey, wrapAlgorithm);
crypto.subtle.unwrapKey(format, wrapped, unwrappingKey, unwrapAlgorithm, keyAlgorithm, extractable, usages);
// Formats: 'raw', 'jwk', 'spki', 'pkcs8'. Algorithms:
//   digest          SHA-1, SHA-256, SHA-384, SHA-512
//   sign, verify    HMAC, RSASSA-PKCS1-v1_5, RSA-PSS, ECDSA, Ed25519
//   encrypt         AES-GCM, AES-CBC, AES-CTR, RSA-OAEP
//   wrap            those, and AES-KW
//   derive          ECDH, X25519, HKDF, PBKDF2
// Curves: P-256, P-384, P-521. The operating system's cryptography does the work
// on Windows, OpenSSL elsewhere. Not on Windows: Ed25519 (a NotSupportedError).
// A CryptoKey goes through postMessage and into IndexedDB, extractable or not.


// -----------------------------------------------------------------------------
// Encoding
// -----------------------------------------------------------------------------

new TextEncoder();                       // encode(string) → Uint8Array
new TextDecoder(encoding?);              // decode(buffer) → string
// encodings: utf-8, utf-16le ('utf-16'), utf-16be, windows-1252 ('latin1',
// 'ascii', ...), by their Encoding Standard labels; any other label is a
// RangeError. A leading BOM is dropped unless { ignoreBOM: true }.

new TextEncoderStream();                 // TransformStream: string chunks → Uint8Array chunks
new TextDecoderStream(encoding?);        // TransformStream: Uint8Array chunks → string chunks


// -----------------------------------------------------------------------------
// Streams
// -----------------------------------------------------------------------------

new ReadableStream({ start, pull, cancel });
// Methods: getReader(), pipeThrough(transform), pipeTo(writable), tee(), cancel()
// Reader: read() → { value, done }, cancel(), releaseLock()

new WritableStream({ start, write, close, abort });
// Methods: getWriter(), abort()
// Writer: write(chunk), close(), abort(), releaseLock()

// ── Compression Streams ──
// Incremental codecs behind the web-standard classes.
// format: 'gzip' (RFC 1952) | 'deflate' (ZLIB-wrapped, RFC 1950) |
//         'deflate-raw' (raw DEFLATE, RFC 1951) | 'brotli' (RFC 7932) |
//         'zstd' (RFC 8878), anything else → TypeError.
// Chunks written must be BufferSource (ArrayBuffer or view); other types
// error the stream with TypeError. Output arrives as Uint8Array chunks as
// the codec produces them (nothing buffers whole inputs), at most 256 MB
// decompressed. Decompression errors (corrupt data, truncated stream, trailing garbage,
// gzip crc/size mismatch) error the stream with TypeError.

new CompressionStream(format);           // { readable, writable }
new DecompressionStream(format);         // { readable, writable }

// Example: gzip round-trip
const gzipped = source.pipeThrough(new CompressionStream('gzip'));
const restored = gzipped.pipeThrough(new DecompressionStream('gzip'));


// -----------------------------------------------------------------------------
// WebSocket
// -----------------------------------------------------------------------------

const ws = new WebSocket(url, protocols?);
ws.readyState;           // WebSocket.CONNECTING (0), OPEN (1), CLOSING (2), CLOSED (3)
ws.send(data);           // string, ArrayBuffer, or Uint8Array, of any size; never waits:
                         // what the network does not take at once goes as it can, in order
ws.bufferedAmount;       // bytes sent that the network has not taken yet; falls between frames, never within one
ws.close(code?, reason?); // after all that was sent before it
ws.onopen = fn;
ws.onclose = fn;         // event: { code, reason, wasClean }
ws.onmessage = fn;       // event: { data }
ws.onerror = fn;
ws.addEventListener(type, listener);
ws.removeEventListener(type, listener);
ws.binaryType;           // 'blob' (default) or 'arraybuffer'


// -----------------------------------------------------------------------------
// WebSocketServer, RFC 6455 server (also require('websocket-server'))
// -----------------------------------------------------------------------------
//
// Serves ws:// connections on a raw TCP listener (the `net` module). Delivered
// sockets mirror the WebSocket CLIENT surface above, so handler code is
// symmetric across both ends.
//
// SECURITY: binds 127.0.0.1 unless options.host is given explicitly, a
// listener is a real port on the user's machine.
//
// v1 notes:
//   - No TLS serving (no wss:// listener; the CLIENT does support wss://).
//   - No permessage-deflate (the extension offer is simply not acknowledged).
//   - Subprotocols are not negotiated (Sec-WebSocket-Protocol ignored).
//   - Client frames MUST be masked (RFC 6455): unmasked input fails the
//     connection with close code 1002. Server frames are never masked.
//   - Fragmented messages are reassembled; ping frames are answered with pong
//     automatically; close handshake carries code + reason both ways.

const wss = new WebSocketServer({ port, host? });  // port 0 → ephemeral
wss.address();                 // → { address, port, family }
wss.clients;                   // live server-side sockets (array)
wss.close(cb?);                // 1001 "going away" to clients, then stop listening
wss.on('listening', fn);
wss.on('connection', (ws, request) => {});
// request: { url, headers } from the HTTP upgrade (headers lowercased)
wss.on('close' | 'error', fn);

// The `ws` handed to 'connection' looks like a client WebSocket, already OPEN:
//   ws.readyState / ws.send(data) / ws.close(code?, reason?)
//   ws.onmessage / ws.onclose / ws.onerror (+ addEventListener)
//   ws.binaryType ('blob' default → Uint8Array messages; 'arraybuffer' → ArrayBuffer)
// plus server-side extras: ws.remoteAddress, ws.remotePort, ws.url, ws.headers.

// Example: echo server + the standard client, one process
const echo = new WebSocketServer({ port: 0 });
echo.on('connection', (ws) => { ws.onmessage = (ev) => ws.send(ev.data); });
const client = new WebSocket('ws://127.0.0.1:' + echo.address().port + '/');
client.onopen = () => client.send('hi');
client.onmessage = (ev) => { client.close(1000); echo.close(); };


// -----------------------------------------------------------------------------
// EventSource (Server-Sent Events)
// -----------------------------------------------------------------------------

const es = new EventSource(url, options?);
// options: { withCredentials }
es.readyState;           // EventSource.CONNECTING (0), OPEN (1), CLOSED (2)
es.close();
es.onopen = fn;
es.onmessage = fn;       // event: { data, lastEventId, type }
es.onerror = fn;
es.addEventListener(type, listener);
es.removeEventListener(type, listener);


// -----------------------------------------------------------------------------
// Blob
// -----------------------------------------------------------------------------

new Blob(parts?, options?);              // parts: array of (string | ArrayBuffer | TypedArray | Blob)
                                         // options: { type }, MIME type string
// Properties:
//   size                                  // total byte length
//   type                                  // MIME type (lowercase, '' if unset)
// Methods:
//   text()             → Promise<string>            // UTF-8 decode
//   arrayBuffer()      → Promise<ArrayBuffer>       // raw bytes copy
//   bytes()            → Promise<Uint8Array>        // raw bytes as Uint8Array
//   slice(start?, end?, contentType?) → Blob        // byte range; contentType overrides .type
// Note: brokit Blob does NOT implement .stream(). Use arrayBuffer() and wrap manually
// in a ReadableStream if you need a stream.

// Example
const b = new Blob(['hello, ', 'world'], { type: 'text/plain' });
b.size;                       // 12
b.type;                       // 'text/plain'
await b.text();               // 'hello, world'
const tail = b.slice(7);      // Blob of 'world'


// -----------------------------------------------------------------------------
// FormData
// -----------------------------------------------------------------------------

new FormData();
new FormData(form, submitter?);   // what the form would submit, with the button that submits it. The form hears
                                  // `formdata` first, whose listeners may change event.formData.
                                  // A hidden `_charset_` is 'UTF-8', a `dirname` adds the text's 'ltr' or 'rtl',
                                  // and an image button is `name.x` and `name.y`, where its picture was clicked
// Methods: append, set, get, getAll, has, delete, entries, forEach, keys, values


// -----------------------------------------------------------------------------
// URLPattern
// -----------------------------------------------------------------------------

// Throws a TypeError for what is no pattern, or a relative one without a base.
// A ? after a group makes it optional; one that begins the search is escaped
// there: '/files/:name\\?q=:q'.
new URLPattern(pattern, baseURL?, { ignoreCase }?);       // '/books/:id(\\d+)', 'https://*.example.com/files/*'
new URLPattern({ protocol, hostname, port, pathname, search, hash, username, password, baseURL }, { ignoreCase }?);
urlPattern.test(url, baseURL?);     // boolean; url is a string or an object as above
urlPattern.exec(url, baseURL?);     // null, or { inputs, pathname: { input, groups: { id: '42' } }, search: ..., ... }
urlPattern.pathname;                // each part's pattern; '*' for one that was not given
urlPattern.hasRegExpGroups;


// -----------------------------------------------------------------------------
// AbortController / AbortSignal
// -----------------------------------------------------------------------------

const ac = new AbortController();
ac.signal;               // AbortSignal
ac.abort(reason?);
ac.signal.aborted;       // boolean
ac.signal.reason;
ac.signal.addEventListener('abort', fn);


// -----------------------------------------------------------------------------
// EventTarget
// -----------------------------------------------------------------------------

new EventTarget();
// Methods: addEventListener(type, listener), removeEventListener(type, listener), dispatchEvent(event)


// -----------------------------------------------------------------------------
// MessageChannel / MessagePort
// -----------------------------------------------------------------------------

const mc = new MessageChannel();
mc.port1;                // MessagePort
mc.port2;                // MessagePort
// MessagePort: postMessage(data, transfer), onmessage, addEventListener('message'), start(), close()
// Messages queue until the port starts: setting onmessage starts it (start()
// is for addEventListener). Each message is delivered as its own task, after
// the current script's microtasks, as on the web.


// -----------------------------------------------------------------------------
// Storage (localStorage / sessionStorage)
// -----------------------------------------------------------------------------

localStorage.getItem(key);
localStorage.setItem(key, value);
localStorage.removeItem(key);
localStorage.clear();
localStorage.key(index);
localStorage.length;

// localStorage persists to `.storage.json`: in `bro.app.dataDir` for an app whose
// manifest declares an `id` (read once from `<appDir>/.storage.json` when that is
// where the app kept it before), in `<BRO_APP_HOME>/data/` under a scratch profile,
// else beside the app as `<appDir>/.storage.json`. A document in a subfolder of
// the app keeps its own file at the same relative path. One JSON object of string
// values, rewritten whole (atomically, via a .tmp rename) on every setItem. It is
// a key/value store for small state - a save file belongs in its own file under
// bro.app.dataDir, written with fs (see app-api.js).
// sessionStorage has the same API (always in-memory, not persisted)


// -----------------------------------------------------------------------------
// IndexedDB
// -----------------------------------------------------------------------------

indexedDB.open(name, version?);          // → IDBOpenDBRequest
indexedDB.deleteDatabase(name);          // → IDBOpenDBRequest
indexedDB.databases();                   // → Promise<{ name, version }[]>
indexedDB.cmp(a, b);                     // → -1, 0 or 1, in key order
// Full IDBDatabase / IDBTransaction / IDBObjectStore / IDBCursor API.
// transaction(names, mode, { durability }): 'strict' is on the disk before
// `complete`; 'default' and 'relaxed' leave that to the system.
// objectStoreNames / indexNames are DOMStringLists: the names (an array), with
// contains(name) and item(i).


// -----------------------------------------------------------------------------
// console
// -----------------------------------------------------------------------------

console.log(...args);
console.warn(...args);
console.error(...args);
console.info(...args);
console.debug(...args);
console.time(label);
console.timeEnd(label);
console.timeLog(label, ...args);


// -----------------------------------------------------------------------------
// Timers
// -----------------------------------------------------------------------------

// On a page, a callback that is not a function is code: its text runs as a
// script. A delay past 32 bits wraps, as in browsers (Infinity is 0).
setTimeout(callback, delay?, ...args);   // → id
clearTimeout(id);
setInterval(callback, delay?, ...args);  // → id
clearInterval(id);


// -----------------------------------------------------------------------------
// process (global)
// -----------------------------------------------------------------------------
//
// Minimal Node-compatible process global. Available everywhere, no require().

process.platform;        // 'win32' | 'linux' | 'darwin' (or 'unknown')
process.browser;         // true in a bro page or Worker (browserify's convention:
                         //   a library that finds a global `process` reads it before
                         //   taking the host for Node)
process.cwd();          // → string, current working directory
process.exit(code?);     // terminates the process; default code 0. In a Worker
                         // it ends that Worker, and the app goes on
process.kill(pid, signal?); // → true; signal is a name ('SIGTERM', the default) or a
                         //   number. Signal 0 only asks whether pid exists. Windows
                         //   ends the process for SIGINT/SIGQUIT/SIGTERM/SIGKILL
                         //   (TerminateProcess, exit code 1) and throws ENOSYS for
                         //   other signals. A failure throws Node's error:
                         //   { code: 'ESRCH' | 'EPERM' | 'EINVAL', errno, syscall: 'kill' };
                         //   an unknown signal name is a TypeError.
process.env;            // Proxy, string-keyed environment variables
                         //   read:    process.env.PATH       → string | undefined
                         //   write:   process.env.FOO = 'x'  // updates real env (setenv)
                         //   delete:  delete process.env.FOO
                         //   has:     'FOO' in process.env
                         // Under bro's app permissions (docs/apps.md): without `env`
                         //   an app sees only the variables every app sees (who and
                         //   where it is: user, home, temp, PATH, locale, LC_*, XDG_*,
                         //   the desktop, the machine, BRO_*, CI); the others are
                         //   absent, not refused. A write it may not make lands in an
                         //   app-local overlay: it reads it back and child_process
                         //   children inherit it, but the real environment is unchanged.
                         // What an app holds open under a capability it loses while
                         //   running is closed with an Error named 'PermissionRevoked'
                         //   (code EACCES): net sockets and servers and dgram sockets
                         //   emit 'error' then close; a WebSocket errors (event.error)
                         //   and closes with 1008; a fetch rejects or its body stream
                         //   errors; a child is killed and emits 'error' before 'exit';
                         //   an fs.watch watcher emits 'error' and closes.

// Example
if (process.platform === 'win32') {
  console.log('home:', process.env.USERPROFILE);
} else {
  console.log('home:', process.env.HOME);
}
if (!process.env.API_KEY) process.exit(1);


// -----------------------------------------------------------------------------
// navigator (global)
// -----------------------------------------------------------------------------

navigator.userAgent;
navigator.language;
navigator.languages;
navigator.platform;
navigator.onLine;


// -----------------------------------------------------------------------------
// TreeWalker / NodeIterator / NodeFilter
// -----------------------------------------------------------------------------
//
// The web's (DOM Traversal), in a page.

document.createTreeWalker(root, whatToShow?, filter?);
// whatToShow: bitmask of NodeFilter.SHOW_* (default SHOW_ALL)
// filter:     function(node) → NodeFilter.FILTER_*  (or { acceptNode: fn })
//
// Properties:
//   root, whatToShow, filter, currentNode
// Navigation methods (each returns the new currentNode, or null):
//   parentNode(), firstChild(), lastChild(),
//   nextSibling(), previousSibling(),
//   nextNode(), previousNode()

document.createNodeIterator(root, whatToShow?, filter?);
// nextNode(), previousNode(); referenceNode, pointerBeforeReferenceNode.
// Its place stays in the tree as nodes are removed.

NodeFilter.SHOW_ALL;         // 0xFFFFFFFF
NodeFilter.SHOW_ELEMENT;      // 0x1
NodeFilter.SHOW_TEXT;         // 0x4
NodeFilter.SHOW_COMMENT;      // 0x80
// (also SHOW_ATTRIBUTE, SHOW_CDATA_SECTION, SHOW_PROCESSING_INSTRUCTION,
//  SHOW_DOCUMENT, SHOW_DOCUMENT_TYPE, SHOW_DOCUMENT_FRAGMENT, ...)
NodeFilter.FILTER_ACCEPT;     // 1, yield this node
NodeFilter.FILTER_REJECT;     // 2, skip node and its subtree
NodeFilter.FILTER_SKIP;       // 3, skip node, but recurse into children

// Example, collect every <a> under document.body
const walker = document.createTreeWalker(
  document.body,
  NodeFilter.SHOW_ELEMENT,
  (n) => n.tagName === 'A' ? NodeFilter.FILTER_ACCEPT : NodeFilter.FILTER_SKIP,
);
const links = [];
let node;
while ((node = walker.nextNode())) links.push(node);


// -----------------------------------------------------------------------------
// Other globals
// -----------------------------------------------------------------------------

structuredClone(value);
atob(base64);                            // base64 → binary string
btoa(string);                            // binary string → base64
queueMicrotask(callback);
