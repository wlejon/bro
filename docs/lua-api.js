/**
 * =============================================================================
 * bro.lua — Lua 5.4 JIT & Coroutines on the Shared Brass GC Heap (brasslua)
 * =============================================================================
 *
 * Exposes `brasslua` (Lua 5.4 compiled via Brass MIR) inside the active Bronze
 * JavaScript realm on the exact same `brass::gc::Heap` (One Heap Rule). Lua
 * scripts and coroutines can read and mutate live JavaScript objects, DOM
 * nodes, TypedArrays, and `bro.*` namespaces with zero JSON serialization.
 *
 * Provided by the optional `lua` runtime capability pack (`libbro_ext_lua`);
 * check `bro.lua.available` before calling. Pages may also embed Lua directly
 * with `<script type="text/lua">` or `<script type="text/lua" src="mod.lua">`.
 *
 * Interop rules (`brasslua::bronze_bridge`):
 *   - Plain Lua 1-based sequences convert to 0-based JS Arrays; plain records
 *     convert to JS Objects.
 *   - JS objects passed into Lua are wrapped as live shared-heap host objects
 *     by default (pass `{ convertTables: true }` to copy plain containers into
 *     1-based Lua tables instead).
 *   - Lua `nil` maps to JS `undefined`; Lua global `null` maps to JS `null`.
 *   - Lua globals `await(promise)` and `totable(jsObj)` are installed automatically.
 *
 * @example
 *   if (bro.lua.available) {
 *     bro.lua.setGlobal('world', { score: 10 });
 *     const next = bro.lua.eval('world.score = world.score + 5; return world.score');
 *   }
 */

/**
 * Execution options for `bro.lua.eval` and `bro.lua.evalFile`.
 * @typedef {Object} LuaEvalOptions
 * @property {string} [sourceName="=eval"] - Chunk name shown in stack traces
 * @property {'auto'|'baseline'|'interp'} [tier="auto"] - Brass execution tier
 * @property {boolean} [multiReturn=false] - Return an Array of all Lua return values
 */

/**
 * Options for `bro.lua.setGlobal`.
 * @typedef {Object} LuaSetGlobalOptions
 * @property {boolean} [convertTables=false] - Copy plain JS Arrays/Objects into Lua tables instead of live host wrappers
 */

/**
 * True when the `lua` runtime capability pack is loaded.
 * @readonly
 * @type {boolean}
 */
bro.lua.available;

/**
 * Compile and run a Lua 5.4 source chunk in the current Bronze realm on the
 * shared Brass GC heap. Throws a JS Error on syntax or uncaught Lua errors.
 * @param {string} code - Lua 5.4 source code
 * @param {LuaEvalOptions} [opts]
 * @returns {*} Converted return value (or Array when `opts.multiReturn` is true)
 */
bro.lua.eval = function(code, opts) {};

/**
 * Load, compile, and run a Lua 5.4 file in the current Bronze realm.
 * Subject to the app's filesystem read access policy (`readableAssetPath`).
 * @param {string} path - App-relative (`/app/...`, `mod.lua`) or readable path
 * @param {Array<string>} [args] - Optional `arg` table entries passed to the script
 * @param {LuaEvalOptions} [opts]
 * @returns {*} Converted return value
 */
bro.lua.evalFile = function(path, args, opts) {};

/**
 * Bind a JS value into Lua's global `_ENV` table on the shared heap.
 * @param {string} name
 * @param {*} value
 * @param {LuaSetGlobalOptions} [opts]
 */
bro.lua.setGlobal = function(name, value, opts) {};

/**
 * Read a Lua global from `_ENV` and convert/unwrap it for JavaScript.
 * @param {string} name
 * @returns {*}
 */
bro.lua.getGlobal = function(name) {};

/**
 * Return Lua's reported GC memory usage in kilobytes (`collectgarbage('count')`).
 * @returns {number}
 */
bro.lua.memoryKb = function() {};
