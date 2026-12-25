// The agent's Runtime domain: remote objects and their previews, evaluating
// and calling, the console, exceptions and bindings.

#include "cdp/agent_js.h"

namespace bro::cdp {

const std::string& agentSource() {
    static const std::string source = std::string("(function (native) {\n'use strict';\n") + kAgentValues +
                                      kAgentRuntime + kAgentNodes + kAgentDom + kAgentCssText + kAgentCssRules +
                                      kAgentCss + kAgentCssEdit + kAgentAccessibility + kAgentNetwork + kAgentRequests +
                                      kAgentGeolocation + kAgentStorage + "\nreturn A;\n})";
    return source;
}

const char* const kAgentValues = R"JS(
const G = globalThis;
const A = {};
const methods = Object.create(null);   // 'Runtime.evaluate': (params, session) => result, or its promise
const parse = JSON.parse;
const stringify = JSON.stringify;
const tagOf = Object.prototype.toString;
const sourceOf = Function.prototype.toString;

let frame = { frameId: '', loaderId: '', url: '' };
let config = { runtime: false, dom: false, css: false, network: false, fetch: null, headers: {}, offline: false };
let generation = 1;                    // counts the documents this realm has shown

class CdpError extends Error {
  constructor(message, code) { super(message); this.code = code || -32000; }
}

function failure(key, error) {
  const cdp = error instanceof CdpError;
  native.fail(key, cdp ? error.code : -32000, String(cdp ? error.message : (error && error.message) || error));
}

A.dispatch = (key, session, text) => {
  let result;
  try {
    const message = parse(text);
    const method = methods[message.method];
    if (!method) throw new CdpError("'" + message.method + "' wasn't found", -32601);
    result = method(message.params || {}, session);
    if (!(result instanceof Promise)) {
      native.reply(key, stringify(result || {}));
      return;
    }
  } catch (e) {
    failure(key, e);
    return;
  }
  result.then((v) => native.reply(key, stringify(v || {}))).catch((e) => failure(key, e));
};

const send = (method, params, session) => native.event(method, stringify(params), session || '');

// ---- values ---------------------------------------------------------------

const objects = new Map();             // id -> { value, group }
let nextObject = 1;

function hold(value, group) {
  const id = native.compartment + '.' + generation + '.' + nextObject++;
  objects.set(id, { value, group: group || '' });
  return id;
}

function held(id) {
  const entry = objects.get(id);
  if (!entry) throw new CdpError('Could not find object with given id');
  return entry.value;
}

function isNode(v) {
  try { return v === G.document || v instanceof G.Node; } catch (e) { return false; }
}

const kinds = [['RegExp', 'regexp'], ['Date', 'date'], ['Map', 'map'], ['Set', 'set'], ['WeakMap', 'weakmap'],
               ['WeakSet', 'weakset'], ['Promise', 'promise'], ['Error', 'error'], ['ArrayBuffer', 'arraybuffer'],
               ['DataView', 'dataview']].map(([name, subtype]) => [G[name], subtype]);

function subtypeOf(v) {
  if (v === null) return 'null';
  if (Array.isArray(v)) return 'array';
  if (isNode(v)) return 'node';
  for (const [type, subtype] of kinds) {
    try { if (v instanceof type) return subtype; } catch (e) { /* a proxy that throws */ }
  }
  if (ArrayBuffer.isView(v)) return 'typedarray';
  return undefined;
}

function classOf(v) {
  try {
    const c = v.constructor;
    if (typeof c === 'function' && typeof c.name === 'string' && c.name) return c.name;
  } catch (e) { /* a getter that throws */ }
  try { return tagOf.call(v).slice(8, -1); } catch (e) { return 'Object'; }
}

function nodeText(node) {
  if (node.nodeType !== 1) return String(node.nodeName);
  let text = String(node.localName || node.nodeName);
  const id = node.getAttribute('id');
  if (id) text += '#' + id;
  const classes = node.getAttribute('class');
  if (classes) for (const c of classes.split(/\s+/)) if (c) text += '.' + c;
  return text;
}

// An error's stack when it has one: bronze records none, so its name and what
// it says.
function errorText(e) {
  try {
    if (typeof e.stack === 'string' && e.stack) return e.stack;
    const name = String(e.name || classOf(e)), message = String(e.message || '');
    return message ? name + ': ' + message : name;
  } catch (x) { return 'Error'; }
}

function describe(v, subtype, className) {
  try {
    if (typeof v === 'function') return sourceOf.call(v);
    if (subtype === 'array' || subtype === 'typedarray') return className + '(' + v.length + ')';
    if (subtype === 'map' || subtype === 'set') return className + '(' + v.size + ')';
    if (subtype === 'arraybuffer') return className + '(' + v.byteLength + ')';
    if (subtype === 'node') return nodeText(v);
    if (subtype === 'error') return errorText(v);
    if (subtype === 'regexp' || subtype === 'date') return String(v);
  } catch (e) { /* its own methods threw */ }
  return className;
}

// `v` as JSON carries it, for returnByValue.
function plain(v, depth) {
  if (v === null || typeof v === 'string' || typeof v === 'boolean') return v;
  if (typeof v === 'number') return v;
  if (typeof v === 'undefined') return undefined;
  if (typeof v === 'bigint' || typeof v === 'symbol') throw new CdpError("Object couldn't be returned by value");
  if (typeof v === 'function') return {};
  if (depth > 200) throw new CdpError('Object reference chain is too long');
  if (Array.isArray(v)) {
    const out = [];
    for (let i = 0; i < v.length; i++) {
      const item = plain(v[i], depth + 1);
      out.push(item === undefined ? null : item);
    }
    return out;
  }
  const out = {};
  for (const key of Object.keys(v)) {
    const item = plain(v[key], depth + 1);
    if (item !== undefined) out[key] = item;
  }
  return out;
}

const short = (text, length) => (text.length > length ? text.slice(0, length) + '\u2026' : text);

function previewValue(v) {
  const type = typeof v;
  if (v === null) return { type: 'object', subtype: 'null', value: 'null' };
  if (type !== 'object' && type !== 'function') {
    return { type, value: type === 'string' ? short(v, 100) : Object.is(v, -0) ? '-0' : short(String(v), 100) };
  }
  if (type === 'function') return { type, value: '' };
  const subtype = subtypeOf(v), out = { type, value: short(describe(v, subtype, classOf(v)), 100) };
  if (subtype) out.subtype = subtype;
  return out;
}

function objectPreview(v, subtype, className) {
  const out = { type: typeof v, description: short(describe(v, subtype, className), 200), overflow: false, properties: [] };
  if (subtype) out.subtype = subtype;
  const isList = subtype === 'array' || subtype === 'typedarray', limit = isList ? 100 : 5;
  if (subtype === 'map' || subtype === 'set') {
    out.entries = [];
    for (const item of v) {
      if (out.entries.length === 5) { out.overflow = true; break; }
      const entry = (x) => {
        const p = previewValue(x);
        return { type: p.type, subtype: p.subtype, description: p.value, overflow: false, properties: [] };
      };
      out.entries.push(subtype === 'map' ? { key: entry(item[0]), value: entry(item[1]) } : { value: entry(item) });
    }
    return out;
  }
  if (subtype === 'node' || subtype === 'date' || subtype === 'regexp') return out;
  if (isList) {
    for (let i = 0; i < v.length; i++) {
      if (i === limit) { out.overflow = true; break; }
      out.properties.push({ name: String(i), ...previewValue(v[i]) });
    }
    return out;
  }
  for (const name of Object.getOwnPropertyNames(v)) {
    const d = Object.getOwnPropertyDescriptor(v, name);
    if (!d || !d.enumerable) continue;
    if (out.properties.length === limit) { out.overflow = true; break; }
    out.properties.push(d.get || d.set ? { name, type: 'accessor' } : { name, ...previewValue(d.value) });
  }
  return out;
}

// CDP's RemoteObject for `v`. `how`: { group, byValue, preview }.
function remote(v, how) {
  const type = typeof v;
  switch (type) {
    case 'undefined': return { type };
    case 'string': case 'boolean': return { type, value: v };
    case 'number': {
      const description = Object.is(v, -0) ? '-0' : String(v);
      if (Number.isFinite(v) && description !== '-0') return { type, value: v, description };
      return { type, unserializableValue: description, description };
    }
    case 'bigint': return { type, unserializableValue: v + 'n', description: v + 'n' };
    case 'symbol': return { type, description: String(v), objectId: hold(v, how.group) };
  }
  if (v === null) return { type: 'object', subtype: 'null', value: null };
  const subtype = subtypeOf(v), className = type === 'function' ? 'Function' : classOf(v);
  const out = { type, className, description: describe(v, subtype, className) };
  if (subtype) out.subtype = subtype;
  if (how.byValue) return { type, subtype, value: plain(v, 0) };
  out.objectId = hold(v, how.group);
  if (how.preview && type === 'object') {
    try { out.preview = objectPreview(v, subtype, className); } catch (e) { /* its getters threw */ }
  }
  return out;
}

function unpack(arg) {
  if (arg.objectId) return held(arg.objectId);
  const u = arg.unserializableValue;
  if (u !== undefined) return u === '-0' ? -0 : /n$/.test(u) ? BigInt(u.slice(0, -1)) : Number(u);
  return arg.value;
}

let nextException = 1;

function exceptionDetails(thrown, group, text, preview) {
  return { exceptionId: nextException++, text: text || 'Uncaught', lineNumber: 0, columnNumber: 0,
           executionContextId: native.contextOf(''), exception: remote(thrown, { group, preview }) };
}
)JS";

const char* const kAgentRuntime = R"JS(
// ---- evaluating -----------------------------------------------------------

// What a call wants of its answer.
const wants = (p, group) => ({
  group: p.objectGroup || group,
  byValue: !!p.returnByValue || (p.serializationOptions && p.serializationOptions.serialization === 'json'),
  preview: !!p.generatePreview });

function thrownResult(thrown, how, text) {
  return { result: remote(thrown, { group: how.group }),
           exceptionDetails: exceptionDetails(thrown, how.group, text) };
}

// A value as the method's result, once it has settled if that was asked.
function finish(value, how, awaiting) {
  if (!awaiting || value === null || (typeof value !== 'object' && typeof value !== 'function') ||
      typeof value.then !== 'function') return { result: remote(value, how) };
  return Promise.resolve(value).then((v) => ({ result: remote(v, how) }),
                                     (e) => thrownResult(e, how, 'Uncaught (in promise)'));
}

// Runs `source` as the console would: a top-level await makes it a promise.
function evaluate(source, name) {
  if (!native.hasAwait(source)) return { ran: native.run(source, name, false), awaited: false };
  let ran = native.run('(async () => (' + source + '\n))()', name, false);
  if (ran[0] && ran[1] instanceof SyntaxError) ran = native.run('(async () => {' + source + '\n})()', name, false);
  return { ran, awaited: true };
}

methods['Runtime.evaluate'] = (p) => {
  // DevTools asks this as one types, to show the answer ahead of Enter.
  if (p.throwOnSideEffect) throw new CdpError('bro cannot tell whether an expression has side effects');
  const how = wants(p, '');
  const { ran, awaited } = evaluate(String(p.expression), 'devtools://evaluate');
  if (ran[0]) return thrownResult(ran[1], how);
  return finish(ran[1], how, p.awaitPromise || awaited);
};

// Clients send the same few functions over and over: compiled once each.
const functions = new Map();

function functionOf(source) {
  let fn = functions.get(source);
  if (fn) return fn;
  const ran = native.run('(' + source + '\n)', 'devtools://function', true);
  if (ran[0]) throw { thrown: ran[1] };
  fn = ran[1];
  if (typeof fn !== 'function') throw new CdpError('Given expression does not evaluate to a function');
  if (native.paused()) return fn;      // it sees the names of the paused frame
  if (functions.size >= 500) functions.delete(functions.keys().next().value);
  functions.set(source, fn);
  return fn;
}

methods['Runtime.callFunctionOn'] = (p) => {
  const from = p.objectId ? objects.get(p.objectId) : null;
  if (p.objectId && !from) throw new CdpError('Could not find object with given id');
  const how = wants(p, from ? from.group : '');
  const args = (p.arguments || []).map(unpack);
  let fn;
  try {
    fn = functionOf(String(p.functionDeclaration));
  } catch (e) {
    if (e instanceof CdpError) throw e;
    return thrownResult(e.thrown, how);
  }
  let value;
  try {
    value = Reflect.apply(fn, from ? from.value : G, args);
  } catch (e) {
    return thrownResult(e, how);
  }
  return finish(value, how, p.awaitPromise);
};

methods['Runtime.awaitPromise'] = (p) => finish(held(p.promiseObjectId), wants(p, ''), true);

methods['Runtime.releaseObject'] = (p) => { objects.delete(p.objectId); };
A.releaseGroup = (group) => {
  for (const [id, entry] of objects) if (entry.group === group) objects.delete(id);
};

function propertiesOf(target, p, how) {
  const out = [], seen = new Set();
  for (let o = target; o !== null && o !== undefined; o = Object.getPrototypeOf(o)) {
    for (const key of Reflect.ownKeys(o)) {
      if (seen.has(key)) continue;
      seen.add(key);
      if (p.nonIndexedPropertiesOnly && typeof key === 'string' && /^\d+$/.test(key)) continue;
      const d = Reflect.getOwnPropertyDescriptor(o, key);
      if (!d) continue;
      const accessor = !!(d.get || d.set);
      if (p.accessorPropertiesOnly && !accessor) continue;
      const item = { name: String(key), configurable: !!d.configurable, enumerable: !!d.enumerable, isOwn: o === target };
      if (typeof key === 'symbol') item.symbol = remote(key, how);
      if (accessor) {
        item.get = remote(d.get, how);
        item.set = remote(d.set, how);
      } else {
        item.value = remote(d.value, how);
        item.writable = !!d.writable;
      }
      out.push(item);
    }
    if (p.ownProperties) break;
  }
  return out;
}

methods['Runtime.getProperties'] = (p) => {
  const entry = objects.get(p.objectId);
  if (!entry) throw new CdpError('Could not find object with given id');
  const v = entry.value, how = { group: entry.group, preview: !!p.generatePreview };
  const out = { result: propertiesOf(v, p, how) };
  if (p.accessorPropertiesOnly) return out;
  const internal = out.internalProperties = [];
  const proto = Object.getPrototypeOf(v);
  internal.push({ name: '[[Prototype]]', value: remote(proto, how) });
  if (v instanceof Map) internal.push({ name: '[[Entries]]', value: remote(Array.from(v, ([key, value]) => ({ key, value })), how) });
  else if (v instanceof Set) internal.push({ name: '[[Entries]]', value: remote(Array.from(v, (value) => ({ value })), how) });
  return out;
};

// ---- for the debugger (cdp_debugger.cpp) -----------------------------------

A.wrap = (value, how) => stringify(remote(value, parse(how)));
A.wrapGlobal = (how) => stringify(remote(G, parse(how)));
A.wrapResult = (value, how) => stringify({ result: remote(value, parse(how)) });
A.wrapThrown = (thrown, how) => stringify(thrownResult(thrown, parse(how)));
A.argument = (text) => unpack(parse(text).params.newValue || {});

// ---- the console ----------------------------------------------------------

// The last of what was logged and thrown, for a client that comes later.
const LOG_KEPT = 200;
let log = [];

function logged(entry) {
  log.push(entry);
  if (log.length > LOG_KEPT) log.shift();
  if (config.runtime) sendLogged(entry, '');
}

function sendLogged(entry, session) {
  const how = { group: 'console', preview: true };
  if (entry.thrown) {
    const details = exceptionDetails(entry.value, 'console', entry.rejection ? 'Uncaught (in promise)' : 'Uncaught', true);
    send('Runtime.exceptionThrown', { timestamp: entry.time, exceptionDetails: details }, session);
    return;
  }
  send('Runtime.consoleAPICalled', {
    type: entry.type, args: entry.args.map((a) => remote(a, how)), executionContextId: native.contextOf(''),
    timestamp: entry.time, stackTrace: { callFrames: [] } }, session);
}

A.clearConsole = () => { log = []; };

A.exception = (value, rejection) => {
  logged({ thrown: true, value, rejection, time: native.wall() * 1000 });
};

const counts = new Map();
const consoleTypes = {
  log: 'log', info: 'info', warn: 'warning', error: 'error', debug: 'debug', dir: 'dir', dirxml: 'dirxml',
  table: 'table', trace: 'trace', group: 'startGroup', groupCollapsed: 'startGroupCollapsed', groupEnd: 'endGroup',
  clear: 'clear', assert: 'assert', count: 'count' };

function watchConsole() {
  const console = G.console;
  if (!console) return;
  let inside = false;                  // what console.log calls of the console's own
  for (const name of Object.keys(consoleTypes)) {
    const original = console[name];
    if (typeof original !== 'function') continue;
    console[name] = function (...args) {
      if (!inside) {
        inside = true;
        try {
          let shown = args;
          if (name === 'assert') shown = args[0] ? null : args.length > 1 ? args.slice(1) : ['console.assert'];
          if (name === 'count') {
            const label = args.length ? String(args[0]) : 'default', n = (counts.get(label) || 0) + 1;
            counts.set(label, n);
            shown = [label + ': ' + n];
          }
          if (shown) logged({ type: consoleTypes[name], args: shown, time: native.wall() * 1000 });
        } catch (e) { /* what is logged never breaks the page */ }
        inside = false;
      }
      return original.apply(this === undefined ? console : this, args);
    };
  }
}

// ---- bindings and new-document scripts ------------------------------------

A.addBinding = (name) => {
  Object.defineProperty(G, name, {
    configurable: true, writable: true, enumerable: false,
    value: (payload) => { native.binding(name, String(payload)); } });
};

A.runScript = (source, name) => {
  const ran = native.run(source, name, false);
  if (ran[0]) A.exception(ran[1], false);
};

// ---- what the host tells --------------------------------------------------

const onReset = [];                    // when the document goes, or every client has
const onReplay = Object.create(null);  // by domain: (session) => ...

onReplay.Runtime = (session) => { for (const entry of log) sendLogged(entry, session); };

A.setFrame = (text) => { frame = parse(text); };
A.replay = (text) => {
  const { domain, session } = parse(text);
  if (onReplay[domain]) onReplay[domain](session);
};

function forget() {
  objects.clear();
  for (const fn of onReset) fn();
}
A.reset = forget;
A.pageGone = () => {
  generation++;
  log = [];
  counts.clear();
  forget();
};

watchConsole();
)JS";

}  // namespace bro::cdp
