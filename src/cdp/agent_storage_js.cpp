// The agent's storage: DOMStorage, IndexedDB, CacheStorage and what Storage
// clears, each over the API the page itself has.

#include "cdp/agent_js.h"

namespace bro::cdp {

const char* const kAgentStorage = R"JS(
// ---- localStorage and sessionStorage ----------------------------------------

const areaOf = (p) => {
  const id = p.storageId || {};
  const area = id.isLocalStorage ? G.localStorage : G.sessionStorage;
  if (!area) throw new CdpError('Frame not found for the given storage id');
  return area;
};
// Its members from the interface: an item may be called getItem.
const onArea = (area, name, ...args) => G.Storage.prototype[name].call(area, ...args);

methods['DOMStorage.getDOMStorageItems'] = (p) => {
  const area = areaOf(p), entries = [];
  for (let i = 0; ; i++) {
    const key = onArea(area, 'key', i);
    if (key === null) return { entries };
    entries.push([key, onArea(area, 'getItem', key)]);
  }
};
methods['DOMStorage.setDOMStorageItem'] = (p) => { onArea(areaOf(p), 'setItem', String(p.key), String(p.value)); };
methods['DOMStorage.removeDOMStorageItem'] = (p) => { onArea(areaOf(p), 'removeItem', String(p.key)); };
methods['DOMStorage.clear'] = (p) => { onArea(areaOf(p), 'clear'); };

// ---- IndexedDB --------------------------------------------------------------

const answered = (request) => new Promise((resolve, reject) => {
  request.onsuccess = () => resolve(request.result);
  request.onerror = () => reject(new CdpError(String((request.error && request.error.message) || 'The request failed')));
});

// Runs `use` on the database, open for as long as that takes: one left open
// would hold up the page's own versions of it.
async function withDatabase(p, use) {
  const known = await G.indexedDB.databases();
  if (!known.some((d) => d.name === p.databaseName)) throw new CdpError('No database with the given name');
  const request = G.indexedDB.open(p.databaseName);
  const db = await answered(request);
  try { return await use(db); } finally { db.close(); }
}

const storeOf = (db, p, mode) => {
  if (!Array.from(db.objectStoreNames).includes(p.objectStoreName)) throw new CdpError('Could not find object store');
  return db.transaction([p.objectStoreName], mode).objectStore(p.objectStoreName);
};

const keyPathJson = (path) => (Array.isArray(path) ? { type: 'array', array: Array.from(path) }
  : typeof path === 'string' ? { type: 'string', string: path } : { type: 'null' });

const keyFrom = (key) => {
  switch (key.type) {
    case 'number': return key.number;
    case 'string': return key.string;
    case 'date': return new Date(key.date);
    case 'array': return (key.array || []).map(keyFrom);
  }
  throw new CdpError('Can not parse key.', -32602);
};
function rangeFrom(range) {
  if (!range) return undefined;
  const lower = range.lower && keyFrom(range.lower), upper = range.upper && keyFrom(range.upper);
  if (lower === undefined && upper === undefined) return undefined;
  if (upper === undefined) return G.IDBKeyRange.lowerBound(lower, !!range.lowerOpen);
  if (lower === undefined) return G.IDBKeyRange.upperBound(upper, !!range.upperOpen);
  return G.IDBKeyRange.bound(lower, upper, !!range.lowerOpen, !!range.upperOpen);
}

methods['IndexedDB.requestDatabaseNames'] = async () => ({
  databaseNames: G.indexedDB ? (await G.indexedDB.databases()).map((d) => d.name) : [] });

methods['IndexedDB.requestDatabase'] = (p) => withDatabase(p, (db) => {
  const names = Array.from(db.objectStoreNames);
  const objectStores = names.length === 0 ? [] : names.map((name) => {
    const store = db.transaction([name], 'readonly').objectStore(name);
    return { name, keyPath: keyPathJson(store.keyPath), autoIncrement: store.autoIncrement,
             indexes: Array.from(store.indexNames, (indexName) => {
               const index = store.index(indexName);
               return { name: indexName, keyPath: keyPathJson(index.keyPath), unique: index.unique, multiEntry: index.multiEntry };
             }) };
  });
  return { databaseWithObjectStores: { name: db.name, version: db.version, objectStores } };
});

// A page of a store's entries, or of an index's, in its order.
methods['IndexedDB.requestData'] = (p) => withDatabase(p, (db) => new Promise((resolve, reject) => {
  const store = storeOf(db, p, 'readonly'), source = p.indexName ? store.index(p.indexName) : store;
  const how = { group: 'indexeddb', preview: true }, objectStoreDataEntries = [];
  let skip = p.skipCount || 0;
  const request = source.openCursor(rangeFrom(p.keyRange));
  request.onerror = () => reject(new CdpError('Could not open cursor'));
  request.onsuccess = () => {
    const cursor = request.result;
    if (!cursor) { resolve({ objectStoreDataEntries, hasMore: false }); return; }
    if (skip > 0) { const by = skip; skip = 0; cursor.advance(by); return; }
    if (objectStoreDataEntries.length >= p.pageSize) { resolve({ objectStoreDataEntries, hasMore: true }); return; }
    objectStoreDataEntries.push({ key: remote(cursor.key, how), primaryKey: remote(cursor.primaryKey, how), value: remote(cursor.value, how) });
    cursor.continue();
  };
}));

// The generator's next number is not to be read; the largest key says it but
// for keys that were deleted.
methods['IndexedDB.getMetadata'] = (p) => withDatabase(p, async (db) => {
  const store = storeOf(db, p, 'readonly'), auto = store.autoIncrement, counted = answered(store.count());
  const last = auto ? answered(store.openKeyCursor(null, 'prev')) : null;
  const entriesCount = await counted, cursor = last ? await last : null;
  return { entriesCount, keyGeneratorValue: auto ? (cursor && typeof cursor.key === 'number' ? Math.floor(cursor.key) + 1 : 1) : 0 };
});

const written = (store) => new Promise((resolve, reject) => {
  store.transaction.oncomplete = () => resolve({});
  store.transaction.onabort = () => reject(new CdpError('Transaction aborted'));
});
methods['IndexedDB.clearObjectStore'] = (p) => withDatabase(p, (db) => {
  const store = storeOf(db, p, 'readwrite'), done = written(store);
  store.clear();
  return done;
});
methods['IndexedDB.deleteObjectStoreEntries'] = (p) => withDatabase(p, (db) => {
  const range = rangeFrom(p.keyRange);
  if (range === undefined) throw new CdpError('Can not parse key range.', -32602);
  const store = storeOf(db, p, 'readwrite'), done = written(store);
  store.delete(range);
  return done;
});

// One the page holds open is deleted when it lets go.
const deleteDatabase = (name) => new Promise((resolve, reject) => {
  const request = G.indexedDB.deleteDatabase(name);
  request.onsuccess = () => resolve({});
  request.onerror = () => reject(new CdpError('Could not delete database'));
  request.onblocked = () => reject(new CdpError('The page has the database open: it goes once it is closed'));
});
methods['IndexedDB.deleteDatabase'] = (p) => deleteDatabase(p.databaseName);

// ---- the Cache API ------------------------------------------------------------

const cacheIdOf = (name) => native.compartment + '.c:' + name;
async function cacheOf(p) {
  const name = String(p.cacheId).slice(String(native.compartment).length + 3);
  if (!G.caches || !(await G.caches.has(name))) throw new CdpError('Could not find cache');
  return { name, cache: await G.caches.open(name) };
}

methods['CacheStorage.requestCacheNames'] = async (p) => ({
  caches: (G.caches ? await G.caches.keys() : []).map((cacheName) => ({
    cacheId: cacheIdOf(cacheName), securityOrigin: 'bro://app', storageKey: p.storageKey || 'bro://app/', cacheName })) });

methods['CacheStorage.requestEntries'] = async (p) => {
  const { cache } = await cacheOf(p), from = p.skipCount || 0;
  const found = (await cache.keys()).filter((r) => !p.pathFilter || r.url.includes(p.pathFilter));
  const page = found.slice(from, p.pageSize === undefined ? undefined : from + p.pageSize), cacheDataEntries = [];
  for (const request of page) {
    const response = await cache.match(request);
    if (!response) continue;
    cacheDataEntries.push({ requestURL: request.url, requestMethod: request.method, requestHeaders: headersList(request.headers),
      responseTime: 0, responseStatus: response.status, responseStatusText: response.statusText, responseType: 'default',
      responseHeaders: headersList(response.headers) });
  }
  return { cacheDataEntries, returnCount: found.length };
};

methods['CacheStorage.requestCachedResponse'] = async (p) => {
  const { cache } = await cacheOf(p), response = await cache.match(p.requestURL, { ignoreVary: true });
  if (!response) throw new CdpError('Requested entry not found');
  return { response: { body: native.base64(new Uint8Array(await response.arrayBuffer())) } };
};
methods['CacheStorage.deleteCache'] = async (p) => { await G.caches.delete((await cacheOf(p)).name); };
methods['CacheStorage.deleteEntry'] = async (p) => {
  if (!(await (await cacheOf(p)).cache.delete(p.request, { ignoreVary: true }))) throw new CdpError('Requested entry not found');
};

// ---- all of it ------------------------------------------------------------------

const areaSize = (area) => {
  let size = 0;
  for (let i = 0, key; (key = onArea(area, 'key', i)) !== null; i++) size += key.length + onArea(area, 'getItem', key).length;
  return size;
};
methods['Storage.getUsageAndQuota'] = async () => {
  const { usage, quota } = await G.navigator.storage.estimate();
  return { usage, quota, overrideActive: false,
           usageBreakdown: [{ storageType: 'local_storage', usage: areaSize(G.localStorage) }] };
};

// What of `storageTypes` is kept here; cookies are cdp_storage.cpp's.
async function clearStorage(p) {
  const types = String(p.storageTypes).split(','), has = (type) => types.includes(type) || types.includes('all');
  if (has('local_storage')) { onArea(G.localStorage, 'clear'); onArea(G.sessionStorage, 'clear'); }
  if (has('indexeddb') && G.indexedDB) for (const d of await G.indexedDB.databases()) await deleteDatabase(d.name).catch(() => {});
  if (has('cache_storage') && G.caches) for (const name of await G.caches.keys()) await G.caches.delete(name);
}
methods['Storage.clearDataForOrigin'] = clearStorage;
methods['Storage.clearDataForStorageKey'] = clearStorage;
)JS";

}  // namespace bro::cdp
