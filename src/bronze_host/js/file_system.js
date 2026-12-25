// The File System web APIs over host_file_system.cpp's classes and natives:
// the promise-returning methods of the handles, a directory's async iterators,
// FileSystemWritableFileStream, navigator.storage and the pickers.
// See docs/file-system-api.js.
//
// `__bro_file_system` holds the natives. They are synchronous and throw the
// DOMException themselves, so an async function over one rejects with it. The
// installer takes the name off the global once this module has run.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_file_system;
    if (!native) return;

    const Handle = g.FileSystemHandle;
    const FileHandle = g.FileSystemFileHandle;
    const DirectoryHandle = g.FileSystemDirectoryHandle;

    // The most written or copied before other work gets a turn.
    const STEP = 8 * 1024 * 1024;
    const nextTurn = () => new Promise((resolve) => { g.setTimeout(resolve, 0); });

    function domError(name, message) {
        const D = g.DOMException;
        if (typeof D === 'function') return new D(message, name);
        const e = new Error(message);
        e.name = name;
        return e;
    }

    function define(target, methods) {
        for (const name of Object.keys(methods)) {
            Object.defineProperty(target, name, {
                value: methods[name], writable: true, enumerable: true, configurable: true,
            });
        }
    }

    function tag(target, name) {
        Object.defineProperty(target, Symbol.toStringTag, { value: name, configurable: true });
    }

    function position(value, what) {
        const n = Number(value);
        if (!(n >= 0) || n > Number.MAX_SAFE_INTEGER) {
            throw new TypeError(what + ' is not a position in a file');
        }
        return Math.floor(n);
    }

    // ---- FileSystemHandle ----------------------------------------------------

    function wantsWrite(options) {
        const mode = options && options.mode !== undefined ? String(options.mode) : 'read';
        if (mode !== 'read' && mode !== 'readwrite') {
            throw new TypeError("'" + mode + "' is not a permission mode");
        }
        return mode === 'readwrite';
    }

    define(Handle.prototype, {
        isSameEntry: async function isSameEntry(other) {
            return native.same(this, other);
        },
        queryPermission: async function queryPermission(options) {
            return native.permission(this, wantsWrite(options), false);
        },
        requestPermission: async function requestPermission(options) {
            return native.permission(this, wantsWrite(options), true);
        },
    });
    tag(Handle.prototype, 'FileSystemHandle');

    // ---- FileSystemWritableFileStream ----------------------------------------

    function isBuffer(v) {
        return v instanceof ArrayBuffer || ArrayBuffer.isView(v) ||
            (typeof SharedArrayBuffer === 'function' && v instanceof SharedArrayBuffer);
    }

    function isBlob(v) {
        return typeof g.Blob === 'function' && v instanceof g.Blob;
    }

    // Write `data` at `at`; resolves to where it ended.
    async function writeData(swap, data, at) {
        if (data === undefined || data === null) {
            throw new TypeError("write: 'data' is missing");
        }
        if (isBuffer(data)) return at + swap.write(at, data);
        if (!isBlob(data)) return at + swap.write(at, new g.TextEncoder().encode(String(data)));
        const size = data.size;
        for (let from = 0; from < size; from += STEP) {
            if (from > 0) await nextTurn();
            const want = Math.min(STEP, size - from);
            const part = await data.slice(from, from + want).arrayBuffer();
            // A File whose file was changed or removed since it was made.
            if (part.byteLength !== want) {
                throw domError('NotReadableError', 'the Blob could not be read');
            }
            swap.write(at + from, part);
        }
        return at + size;
    }

    // One chunk: data, or a { type: 'write' | 'seek' | 'truncate' } command.
    // Resolves to the stream's position after it.
    async function applyChunk(swap, chunk, at) {
        if (chunk === null || typeof chunk !== 'object' || isBuffer(chunk) || isBlob(chunk)) {
            return writeData(swap, chunk, at);
        }
        switch (chunk.type) {
        case 'write': {
            const given = chunk.position;
            const from = given === undefined || given === null ? at : position(given, 'position');
            return writeData(swap, chunk.data, from);
        }
        case 'seek':
            return position(chunk.position, 'position');
        case 'truncate': {
            const size = position(chunk.size, 'size');
            swap.truncate(size);
            return Math.min(at, size);
        }
        default:
            throw new TypeError("write: 'type' must be 'write', 'seek' or 'truncate'");
        }
    }

    // The swap file refuses everything once discarded, so a stream that
    // failed or was aborted can never commit.
    function sinkOver(swap) {
        let at = 0;
        return {
            async write(chunk) {
                try {
                    at = await applyChunk(swap, chunk, at);
                } catch (e) {
                    swap.discard();
                    throw e;
                }
            },
            async close() { swap.commit(); },
            async abort() { swap.discard(); },
        };
    }

    function send(stream, chunk) {
        if (stream.locked) return Promise.reject(new TypeError('the stream is locked to a writer'));
        const writer = stream.getWriter();
        const written = writer.write(chunk);
        writer.releaseLock();
        return written;
    }

    const construction = {};  // only createWritable has it

    class FileSystemWritableFileStream extends g.WritableStream {
        constructor(key, swap) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super(sinkOver(swap));
        }
        write(data) { return send(this, data); }
        seek(to) { return send(this, { type: 'seek', position: to }); }
        truncate(size) { return send(this, { type: 'truncate', size: size }); }
    }
    tag(FileSystemWritableFileStream.prototype, 'FileSystemWritableFileStream');
    g.FileSystemWritableFileStream = FileSystemWritableFileStream;

    // ---- FileSystemFileHandle ------------------------------------------------

    define(FileHandle.prototype, {
        getFile: async function getFile() {
            return native.file(this);
        },
        createWritable: async function createWritable(options) {
            const keep = !!(options && options.keepExistingData);
            const mode = options && options.mode !== undefined ? String(options.mode) : 'siloed';
            if (mode !== 'siloed' && mode !== 'exclusive') {
                throw new TypeError("'" + mode + "' is not a mode of a writable");
            }
            const swap = native.openWritable(this, keep, mode === 'exclusive');
            try {
                while (!swap.copyStep()) await nextTurn();
            } catch (e) {
                swap.discard();
                throw e;
            }
            return new FileSystemWritableFileStream(construction, swap);
        },
    });
    if (native.worker) {
        define(FileHandle.prototype, {
            createSyncAccessHandle: async function createSyncAccessHandle(options) {
                const mode = options && options.mode !== undefined ? String(options.mode) : 'readwrite';
                return native.openSync(this, mode);
            },
        });
        tag(g.FileSystemSyncAccessHandle.prototype, 'FileSystemSyncAccessHandle');
    }
    tag(FileHandle.prototype, 'FileSystemFileHandle');

    // ---- FileSystemDirectoryHandle -------------------------------------------

    // The folder is read once, at the first next().
    function iterate(directory, itemFor) {
        let list = null;
        let i = 0;
        let ended = false;
        const iterator = {
            async next() {
                if (!ended && list === null) {
                    try {
                        list = native.list(directory);
                    } catch (e) {
                        ended = true;
                        throw e;
                    }
                }
                if (ended || i >= list.length) {
                    ended = true;
                    return { value: undefined, done: true };
                }
                const name = list[i];
                const isFolder = list[i + 1];
                i += 2;
                return { value: itemFor(name, isFolder), done: false };
            },
            return: async function (value) {
                ended = true;
                return { value: value, done: true };
            },
        };
        Object.defineProperty(iterator, Symbol.asyncIterator, { value: function () { return this; } });
        tag(iterator, 'FileSystemDirectoryHandle AsyncIterator');
        return iterator;
    }

    function entries() {
        return iterate(this, (name, isFolder) => [name, native.listed(this, name, isFolder)]);
    }

    define(DirectoryHandle.prototype, {
        getFileHandle: async function getFileHandle(name, options) {
            return native.child(this, String(name), false, !!(options && options.create));
        },
        getDirectoryHandle: async function getDirectoryHandle(name, options) {
            return native.child(this, String(name), true, !!(options && options.create));
        },
        removeEntry: async function removeEntry(name, options) {
            native.remove(this, String(name), !!(options && options.recursive));
        },
        resolve: async function resolve(possibleDescendant) {
            return native.resolve(this, possibleDescendant);
        },
        entries: entries,
        keys: function keys() {
            return iterate(this, (name) => name);
        },
        values: function values() {
            return iterate(this, (name, isFolder) => native.listed(this, name, isFolder));
        },
    });
    Object.defineProperty(DirectoryHandle.prototype, Symbol.asyncIterator, {
        value: entries, writable: true, enumerable: false, configurable: true,
    });
    tag(DirectoryHandle.prototype, 'FileSystemDirectoryHandle');

    // ---- navigator.storage ---------------------------------------------------

    class StorageManager {
        constructor() { throw new TypeError('Illegal constructor'); }
    }
    define(StorageManager.prototype, {
        getDirectory: async function getDirectory() {
            return native.privateFolder();
        },
        estimate: async function estimate() {
            const use = native.storageUse();
            return { usage: use[0], quota: use[1] };
        },
        // An app's data folder is never cleared to make room.
        persist: async function persist() { return true; },
        persisted: async function persisted() { return true; },
    });
    tag(StorageManager.prototype, 'StorageManager');
    g.StorageManager = StorageManager;
    if (g.navigator) {
        Object.defineProperty(g.navigator, 'storage', {
            value: Object.create(StorageManager.prototype), enumerable: true, configurable: true,
        });
    }

    // ---- structuredClone and IndexedDB ---------------------------------------

    // brokit's structured clone (structuredclone.js) asks each registered
    // kind of platform object how it is copied and stored.
    const platformObjects = g.__brokitPlatformObjects;
    if (platformObjects) {
        platformObjects.register({
            name: 'FileSystemHandle',
            prototype: Handle.prototype,
            is: (v) => native.isHandle(v),
            write: (v) => native.describe(v),
            read: (text) => native.revive(text),
        });
    }

    // ---- the pickers ---------------------------------------------------------

    if (native.worker) return;

    const WELL_KNOWN = ['desktop', 'documents', 'downloads', 'music', 'pictures', 'videos'];

    // The folder a dialog opens in, or '' for the one it would choose.
    function startFolder(options) {
        const id = options.id;
        if (id !== undefined && !/^[A-Za-z0-9_-]{0,32}$/.test(String(id))) {
            throw new TypeError("'id' may have up to 32 letters, digits, '_' and '-'");
        }
        const at = options.startIn;
        if (at === undefined) return '';
        if (native.isHandle(at)) return native.folderOf(at);
        if (WELL_KNOWN.indexOf(String(at)) === -1) {
            throw new TypeError("'startIn' is neither a handle nor a well-known folder");
        }
        return '';
    }

    function extensionsOf(accept) {
        const patterns = [];
        for (const type of Object.keys(accept)) {
            if (!/^[^\s/;]+\/[^\s/;]+$/.test(type)) throw new TypeError("'" + type + "' is not a MIME type");
            const given = accept[type];
            for (const ext of Array.isArray(given) ? given : [given]) {
                const text = String(ext);
                if (!/^\.[A-Za-z0-9.+_-]{1,15}$/.test(text) || text.endsWith('.')) {
                    throw new TypeError("'" + text + "' is not a file extension");
                }
                patterns.push(text.slice(1));
            }
        }
        return patterns;
    }

    // `types` as the dialogs' filter string: "Name|ext;ext|Name|*".
    function filterFrom(options) {
        const parts = [];
        const types = options.types === undefined ? [] : Array.from(options.types);
        for (const type of types) {
            const patterns = extensionsOf(type.accept || {});
            // The dialogs' patterns have no '+', so such a type shows everything.
            const plain = patterns.length > 0 && patterns.every((p) => p.indexOf('+') === -1);
            const name = String(type.description === undefined ? '' : type.description).replace(/[|\0]/g, ' ').trim();
            parts.push(name || patterns.map((p) => '*.' + p).join(', ') || 'Files', plain ? patterns.join(';') : '*');
        }
        if (options.excludeAcceptAllOption) {
            if (parts.length === 0) throw new TypeError('excludeAcceptAllOption needs types to choose from');
        } else if (parts.length > 0) {
            parts.push('All files', '*');
        }
        return parts.join('|');
    }

    const cancelled = () => domError('AbortError', 'The user aborted a request.');

    define(g, {
        showOpenFilePicker: async function showOpenFilePicker(options) {
            const o = options || {};
            startFolder(o);
            const multiple = !!o.multiple;
            const paths = await g.showOpenFileDialogAsync(filterFrom(o), multiple);
            if (!paths || paths.length === 0) throw cancelled();
            return (multiple ? paths : paths.slice(0, 1)).map((path) => {
                const handle = native.picked(path, false);
                if (handle.kind !== 'file') throw domError('TypeMismatchError', "'" + handle.name + "' is not a file");
                return handle;
            });
        },
        showSaveFilePicker: async function showSaveFilePicker(options) {
            const o = options || {};
            const folder = startFolder(o);
            const suggested = o.suggestedName === undefined || o.suggestedName === null ? '' : String(o.suggestedName);
            const name = suggested.replace(/[\/\\:*?"<>|\0-\x1f]/g, '_');
            const path = await g.showSaveFileDialogAsync(filterFrom(o), folder && name ? folder + '/' + name : name);
            if (!path) throw cancelled();
            return native.picked(path, true);
        },
        showDirectoryPicker: async function showDirectoryPicker(options) {
            const o = options || {};
            wantsWrite(o);  // a picked folder is granted for both
            const paths = await g.showOpenFolderDialogAsync(startFolder(o), false);
            if (!paths || paths.length === 0) throw cancelled();
            const handle = native.picked(paths[0], false);
            if (handle.kind !== 'directory') throw domError('TypeMismatchError', "'" + handle.name + "' is not a folder");
            return handle;
        },
    });
})();
