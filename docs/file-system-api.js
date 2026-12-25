/**
 * =============================================================================
 * File System API Reference - File and folder handles, pickers, private files
 * =============================================================================
 *
 * The web's File System APIs: handles to files and folders that can be read,
 * written, listed, kept in IndexedDB and posted to a Worker.
 *
 * Where a handle comes from:
 *   - `navigator.storage.getDirectory()`  the app's private folder, in its own
 *     data folder (bro.app.dataDir); it needs no permission
 *   - `showOpenFilePicker()`, `showSaveFilePicker()`, `showDirectoryPicker()`
 *     (pages only), over the dialogs of docs/dialogs-api.js
 *   - `DataTransferItem.getAsFileSystemHandle()` on a dropped file or folder
 *
 * Permissions: what the user picked or dropped is the app's to read and write
 * (a folder with everything in it), and stays so between runs, as with every
 * bro dialog (docs/apps.md, "Files"). A handle is a name, not a permission:
 * each use of it asks what the app may reach at that moment, so a handle whose
 * grant was taken back rejects with NotAllowedError, and `queryPermission` and
 * `requestPermission` say and ask for the `files` permission.
 *
 * Names: a name given to a directory handle is one entry of that folder.
 * '.', '..', separators, control characters, `< > : " | ? *`, a trailing dot
 * or space, and Windows device names (CON, NUL, COM1, ...) are a TypeError on
 * every platform when an entry is made. A link below the folder is neither
 * listed nor followed.
 *
 * Failures reject with a DOMException: NotFoundError, TypeMismatchError (a
 * file where a folder was asked for, or the reverse), NotAllowedError,
 * NoModificationAllowedError (the file is open in another writer, or is
 * read-only), InvalidModificationError (removing a folder that is not empty),
 * QuotaExceededError (the disk is full), AbortError (a cancelled picker).
 *
 * Handles go through `structuredClone`, `postMessage` to Workers and
 * MessagePorts, and IndexedDB. A private handle names a file of the app that
 * reads it back.
 *
 * The work is done on the calling thread. Large Blobs and
 * `keepExistingData` copies go 8 MB at a time, with frames between.
 *
 * @example
 *   // --- Open, change, save in place ------------------------------------------
 *   const [handle] = await showOpenFilePicker({
 *     types: [{ description: 'Scenes', accept: { 'application/json': ['.json'] } }],
 *   });
 *   const scene = JSON.parse(await (await handle.getFile()).text());
 *   const out = await handle.createWritable();
 *   await out.write(JSON.stringify(scene));
 *   await out.close();              // the file changes here, all at once
 *
 * @example
 *   // --- Private files --------------------------------------------------------
 *   const root = await navigator.storage.getDirectory();
 *   const saves = await root.getDirectoryHandle('saves', { create: true });
 *   for await (const [name, entry] of saves) console.log(name, entry.kind);
 *
 * @example
 *   // --- In a Worker ----------------------------------------------------------
 *   const root = await navigator.storage.getDirectory();
 *   const file = await root.getFileHandle('log.bin', { create: true });
 *   const sync = await file.createSyncAccessHandle();
 *   sync.write(bytes, { at: sync.getSize() });
 *   sync.flush();
 *   sync.close();
 *
 * @example
 *   // --- Dropped files and folders --------------------------------------------
 *   zone.addEventListener('drop', async (e) => {
 *     e.preventDefault();
 *     // Ask for all of them before the first await.
 *     const handles = [...e.dataTransfer.items].map((i) => i.getAsFileSystemHandle());
 *     for (const h of await Promise.all(handles)) if (h) open(h);
 *   });
 */

/**
 * A file or a folder. Not constructible.
 */
class FileSystemHandle {

  /**
   * 'file' or 'directory'.
   * @readonly
   * @type {string}
   */
  kind;

  /**
   * The entry's own name; '' for the private folder's root.
   * @readonly
   * @type {string}
   */
  name;

  /**
   * @param {FileSystemHandle} other
   * @returns {Promise<boolean>} Whether both name the same entry.
   */
  isSameEntry(other) {}

  /**
   * Whether the app may use the entry now, without asking the user.
   * @param {{mode?: string}} [options] mode: 'read' (default) or 'readwrite'
   * @returns {Promise<string>} 'granted', 'denied', or 'prompt' when
   *   requestPermission would ask.
   */
  queryPermission(options) {}

  /**
   * The same, asking the user for the `files` permission when it is undecided.
   * @param {{mode?: string}} [options] mode: 'read' (default) or 'readwrite'
   * @returns {Promise<string>}
   */
  requestPermission(options) {}

}

/**
 * A file.
 */
class FileSystemFileHandle extends FileSystemHandle {

  /**
   * The file as it is now. The bytes are read from the disk when the File is
   * read, so read it before writing the file again. A file outside the
   * private folder has bro's `path` too (docs/file-api.js).
   * @returns {Promise<File>}
   */
  getFile() {}

  /**
   * A stream that writes the file. It writes beside the file and replaces it
   * on `close()`: until then, and after an abort, an error or a crash, the
   * file is as it was. Several may be open; the last to close wins.
   *
   * @param {{keepExistingData?: boolean, mode?: string}} [options]
   *   keepExistingData: start from the present contents, not an empty file.
   *   mode: 'siloed' (default), or 'exclusive' to be the only writer.
   * @returns {Promise<FileSystemWritableFileStream>}
   */
  createWritable(options) {}

  /**
   * Workers only, and only for files in `navigator.storage.getDirectory()`:
   * the file itself, read and written synchronously.
   *
   * @param {{mode?: string}} [options] 'readwrite' (default: nothing else has
   *   the file open), 'read-only' or 'readwrite-unsafe' (shared with handles
   *   of the same mode)
   * @returns {Promise<FileSystemSyncAccessHandle>}
   */
  createSyncAccessHandle(options) {}

}

/**
 * A folder. `for await (const [name, handle] of folder)` walks it, as
 * `entries()` does.
 */
class FileSystemDirectoryHandle extends FileSystemHandle {

  /**
   * @param {string} name
   * @param {{create?: boolean}} [options] create: make an empty file when missing
   * @returns {Promise<FileSystemFileHandle>}
   */
  getFileHandle(name, options) {}

  /**
   * @param {string} name
   * @param {{create?: boolean}} [options] create: make the folder when missing
   * @returns {Promise<FileSystemDirectoryHandle>}
   */
  getDirectoryHandle(name, options) {}

  /**
   * @param {string} name
   * @param {{recursive?: boolean}} [options] recursive: a folder with all in it
   * @returns {Promise<void>}
   */
  removeEntry(name, options) {}

  /**
   * @param {FileSystemHandle} possibleDescendant
   * @returns {Promise<string[]|null>} The names from this folder down to the
   *   entry ([] for the folder itself), or null when it is not in it.
   */
  resolve(possibleDescendant) {}

  /**
   * The entries, by name, as they were when the first was asked for.
   * @returns {AsyncIterator<Array>} `[name, handle]` pairs
   */
  entries() {}

  /**
   * @returns {AsyncIterator<string>}
   */
  keys() {}

  /**
   * @returns {AsyncIterator<FileSystemHandle>}
   */
  values() {}

}

/**
 * createWritable's stream: a WritableStream, so `pipeTo` and `getWriter()`
 * work on it. `close()` replaces the file; `abort()` leaves it as it was.
 */
class FileSystemWritableFileStream extends WritableStream {

  /**
   * Write at the stream's position and move past it. A command does what it
   * says: `{ type: 'write', data, position }`, `{ type: 'seek', position }`,
   * `{ type: 'truncate', size }`. A gap past the end is filled with zeros.
   * @param {(string|ArrayBuffer|ArrayBufferView|Blob|Object)} data
   * @returns {Promise<void>}
   */
  write(data) {}

  /**
   * @param {number} position
   * @returns {Promise<void>}
   */
  seek(position) {}

  /**
   * Cut the file to `size` bytes, or lengthen it with zeros.
   * @param {number} size
   * @returns {Promise<void>}
   */
  truncate(size) {}

}

/**
 * createSyncAccessHandle's handle (Workers only). Close it to let others open
 * the file.
 */
class FileSystemSyncAccessHandle {

  /**
   * @readonly
   * @type {string}
   */
  mode;

  /**
   * Fill `buffer` from the file, at `at` or where the last read or write ended.
   * @param {(ArrayBuffer|ArrayBufferView)} buffer
   * @param {{at?: number}} [options]
   * @returns {number} The bytes read: fewer than asked for at the end.
   */
  read(buffer, options) {}

  /**
   * @param {(ArrayBuffer|ArrayBufferView)} buffer
   * @param {{at?: number}} [options]
   * @returns {number} The bytes written.
   */
  write(buffer, options) {}

  /**
   * @param {number} size
   */
  truncate(size) {}

  /**
   * @returns {number}
   */
  getSize() {}

  /**
   * Have what was written reach the disk.
   */
  flush() {}

  close() {}

}

/**
 * `navigator.storage`, in pages and Workers.
 */
class StorageManager {

  /**
   * The app's private folder, made on first use.
   * @returns {Promise<FileSystemDirectoryHandle>}
   */
  getDirectory() {}

  /**
   * `usage`: the bytes in the app's data folder. `quota`: those and what is
   * free on its disk.
   * @returns {Promise<{usage: number, quota: number}>}
   */
  estimate() {}

  /**
   * Resolves to true: an app's data is never cleared to make room.
   * @returns {Promise<boolean>}
   */
  persist() {}

  /**
   * @returns {Promise<boolean>} true
   */
  persisted() {}

}

/**
 * Pick files to open. A cancelled dialog rejects with an AbortError.
 *
 * @param {Object} [options]
 * @param {Array<{description?: string, accept: Object}>} [options.types]
 *   accept: MIME type to extension or extensions, each with its dot
 *   (`{ 'image/png': ['.png'] }`)
 * @param {boolean} [options.excludeAcceptAllOption] leave out "All files"
 * @param {boolean} [options.multiple]
 * @returns {Promise<FileSystemFileHandle[]>}
 */
function showOpenFilePicker(options) {}

/**
 * Pick where to save. The file is made, or emptied when it exists, as the
 * dialog is answered.
 *
 * @param {Object} [options] `types` and `excludeAcceptAllOption` as above
 * @param {string} [options.suggestedName]
 * @param {(FileSystemHandle|string)} [options.startIn] A handle whose folder
 *   the dialog opens in. The well-known names ('documents', ...) are accepted
 *   and leave the folder to the system.
 * @returns {Promise<FileSystemFileHandle>}
 */
function showSaveFilePicker(options) {}

/**
 * Pick a folder. It is granted for reading and writing whatever `mode` says.
 *
 * @param {Object} [options]
 * @param {string} [options.mode] 'read' or 'readwrite'
 * @param {(FileSystemHandle|string)} [options.startIn] As above
 * @returns {Promise<FileSystemDirectoryHandle>}
 */
function showDirectoryPicker(options) {}
