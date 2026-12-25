/**
 * =============================================================================
 * bro.zip - zip, tar and gzip archives
 * =============================================================================
 *
 * Reads and writes zip (stored and deflate, zip64, UTF-8 names), tar and
 * tar.gz, from and to files or bytes, in pages and Workers. Checksums and sizes
 * are verified as entries are read. Opening an archive reads only its listing.
 * Encrypted entries are listed and cannot be read.
 *
 * Paths follow the app's file access (docs/apps.md).
 *
 * @example
 *   const z = bro.zip.open('report.zip');
 *   for (const e of z.list()) console.log(e.name, e.size, e.date);
 *   const text = z.text('notes/readme.txt');
 *   z.extract('out');
 *
 *   bro.zip.create('site.zip').addFolder('dist');   // add..., then finish()
 *   const bytes = bro.zip.pack({ 'a.txt': 'hello', 'b/c.bin': new Uint8Array(4) });
 */

/**
 * What an archive may expand to before it is refused.
 * @typedef {Object} ZipLimits
 * @property {number} [maxEntries=1000000]
 * @property {number} [maxEntryBytes=4294967296] - of one entry
 * @property {number} [maxTotalBytes=17179869184] - of `extract` and `unpack`
 * @property {number} [maxRatio=200] - decompressed to compressed bytes, asked of entries over 64 MiB
 */

/**
 * @typedef {Object} ZipEntry
 * @property {string} name - `/` between folders; a folder's ends in `/`
 * @property {number} size
 * @property {number} compressedSize
 * @property {boolean} directory
 * @property {(Date|null)} date
 * @property {(string|number)} method - 'stored', 'deflate', or the number of a method that is not read
 * @property {number} crc32
 * @property {number} mode - Unix permission bits, 0 when the archive has none
 * @property {boolean} encrypted
 * @property {boolean} link - a symbolic link; never extracted
 * @property {string} linkTarget
 * @property {string} comment
 */

/**
 * @typedef {Object} ZipEntryOptions
 * @property {Date} [date] - now, or for a file its own
 * @property {number} [level=6] - 0 to 9
 * @property {boolean} [store=false] - keep it uncompressed
 * @property {number} [mode] - Unix permission bits
 * @property {string} [comment]
 */

/** An archive opened by `bro.zip.open`. */
class ZipArchive {
  /** 'zip' or 'tar' @readonly @type {string} */
  format;
  /** @readonly @type {string} */
  comment;
  /** The number of entries. @readonly @type {number} */
  length;
  /** @returns {Array<ZipEntry>} */
  list() {}
  /** @returns {Array<string>} */
  names() {}
  /** @param {string} name @returns {boolean} */
  has(name) {}
  /** @param {string} name @returns {(ZipEntry|null)} */
  entry(name) {}
  /** An entry's bytes. @param {(string|number)} name - or its place in `list()` @returns {Uint8Array} */
  read(name) {}
  /** An entry as UTF-8 text. @param {(string|number)} name @returns {string} */
  text(name) {}
  /** Reads an entry in pieces. @param {(string|number)} name @returns {ZipEntryReader} */
  reader(name) {}
  /**
   * Writes the entries below a folder. Nothing is written when one of them has a
   * name that would leave it (`../x`, `/x`, `C:x`) or is a link.
   * @param {string} dir
   * @param {{filter?: (((entry: ZipEntry) => boolean)|Array<string>), overwrite?: boolean}} [options] - an existing file is an error without `overwrite`
   * @returns {{files: number, directories: number, bytes: number}}
   */
  extract(dir, options) {}
  /** Lets go of the file. */
  close() {}
}

/** An entry read in pieces. */
class ZipEntryReader {
  /** Up to `n` more bytes; null at the end, by when the checksum has been verified. @param {number} [n=65536] @returns {(Uint8Array|null)} */
  read(n) {}
}

/** An archive being written, from `bro.zip.create`. */
class ZipWriter {
  /** @param {string} name @param {(string|Uint8Array|ArrayBuffer)} data @param {ZipEntryOptions} [options] @returns {ZipWriter} */
  add(name, data, options) {}
  /** Adds a file from disk, read in pieces. @param {string} name @param {string} path @param {ZipEntryOptions} [options] @returns {ZipWriter} */
  addFile(name, path, options) {}
  /**
   * Adds all that is below a folder, in the order of the names; links are left out.
   * @param {string} dir
   * @param {{prefix?: string, filter?: ((name: string) => boolean), level?: number, date?: Date}} [options]
   * @returns {number} the files added
   */
  addFolder(dir, options) {}
  /** An empty folder. @param {string} name @param {ZipEntryOptions} [options] @returns {ZipWriter} */
  folder(name, options) {}
  /** Starts an entry that `write` fills and `end` completes. @param {string} name @param {ZipEntryOptions} [options] @returns {ZipWriter} */
  begin(name, options) {}
  /** @param {(string|Uint8Array|ArrayBuffer)} data @returns {ZipWriter} */
  write(data) {}
  /** @returns {ZipWriter} */
  end() {}
  /** The bytes written so far, which the writer then forgets: for sending an archive on as it is made. Between entries, and not when writing to a file. @returns {Uint8Array} */
  take() {}
  /** Completes the archive. @param {{comment?: string}} [options] @returns {(Uint8Array|number)} its bytes (those not taken yet), or for a file its size */
  finish(options) {}
}

/**
 * Opens a zip, tar or tar.gz, told apart by its first bytes.
 * @param {(string|Uint8Array|ArrayBuffer)} source - a path or bytes
 * @param {ZipLimits} [limits]
 * @returns {ZipArchive}
 */
bro.zip.open = function(source, limits) {};

/**
 * Starts an archive in a file, or in memory without a path. `format` is 'zip',
 * 'tar' or 'tar.gz', and otherwise follows from the path's ending.
 * @param {(string|{format?: string, level?: number})} [path]
 * @param {{format?: string, level?: number}} [options]
 * @returns {ZipWriter}
 */
bro.zip.create = function(path, options) {};

/**
 * An archive of an object's names and their contents.
 * @param {Object<string, (string|Uint8Array|ArrayBuffer)>} files
 * @param {{format?: string, level?: number, date?: Date}} [options]
 * @returns {Uint8Array}
 */
bro.zip.pack = function(files, options) {};

/**
 * Every file of an archive by its name.
 * @param {(string|Uint8Array|ArrayBuffer)} source
 * @param {ZipLimits} [limits]
 * @returns {Object<string, Uint8Array>}
 */
bro.zip.unpack = function(source, limits) {};

/** @param {(string|Uint8Array|ArrayBuffer)} data @param {{level?: number}} [options] @returns {Uint8Array} */
bro.zip.gzip = function(data, options) {};

/** @param {(Uint8Array|ArrayBuffer)} data @param {{maxBytes?: number}} [options] @returns {Uint8Array} */
bro.zip.gunzip = function(data, options) {};
