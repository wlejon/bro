// The application panel's work: localStorage and sessionStorage with their
// events, databases, caches, and clearing them.

const { launch, page, fixture } = require('./cdp_client.js');

const served = launch(fixture);
const c = page(served);
for (const domain of ['DOMStorage', 'IndexedDB', 'CacheStorage']) c.call(domain + '.enable');
const { frameTree } = c.call('Page.getFrameTree');
const { storageKey } = c.call('Storage.getStorageKey', { frameId: frameTree.frame.id });
assert(storageKey === 'bro://app/', 'the key: ' + storageKey);

// ── localStorage ───────────────────────────────────────────────────────────
{
    const storageId = { storageKey, isLocalStorage: true };
    c.value('localStorage.clear(), sessionStorage.clear(), localStorage.setItem("getItem", "one"), sessionStorage.setItem("s", "two"), 0');
    const items = (isLocalStorage) => JSON.stringify(c.call('DOMStorage.getDOMStorageItems', { storageId: { storageKey, isLocalStorage } }).entries);
    assert(items(true) === '[["getItem","one"]]' && items(false) === '[["s","two"]]', 'both: ' + items(true) + items(false));
    const added = c.event('DOMStorage.domStorageItemAdded', (p) => p.key === 'getItem').params;
    assert(added.newValue === 'one' && added.storageId.isLocalStorage && added.storageId.storageKey === storageKey, 'told of: ' + JSON.stringify(added));

    c.call('DOMStorage.setDOMStorageItem', { storageId, key: 'getItem', value: 'three' });
    const updated = c.event('DOMStorage.domStorageItemUpdated').params;
    assert(updated.oldValue === 'one' && updated.newValue === 'three', 'changed: ' + JSON.stringify(updated));
    // Asked by its name: as a property, an item called getItem is the method.
    assert(c.value('localStorage.key(0) + "," + localStorage.getItem("getItem")') === 'getItem,three', 'the page has it');
    c.call('DOMStorage.removeDOMStorageItem', { storageId, key: 'getItem' });
    c.event('DOMStorage.domStorageItemRemoved', (p) => p.key === 'getItem');
    c.call('DOMStorage.clear', { storageId: { storageKey, isLocalStorage: false } });
    c.event('DOMStorage.domStorageItemsCleared', (p) => !p.storageId.isLocalStorage);
    assert(items(false) === '[]', 'cleared');
}

// ── IndexedDB ──────────────────────────────────────────────────────────────
{
    c.value(`new Promise((done, fail) => {
        const r = indexedDB.open('shop', 3);
        r.onupgradeneeded = () => {
            const s = r.result.createObjectStore('goods', { keyPath: 'id', autoIncrement: true });
            s.createIndex('byName', 'name', { unique: false });
            r.result.createObjectStore('plain');
        };
        r.onerror = () => fail(r.error);
        r.onsuccess = () => {
            const t = r.result.transaction(['goods'], 'readwrite');
            for (const name of ['pear', 'apple', 'fig', 'plum']) t.objectStore('goods').add({ name });
            t.oncomplete = () => { r.result.close(); done(0); };
        };
    })`);
    const of = { storageKey, databaseName: 'shop', objectStoreName: 'goods' };
    assert(c.call('IndexedDB.requestDatabaseNames', { storageKey }).databaseNames.includes('shop'), 'its name');
    const { databaseWithObjectStores: db } = c.call('IndexedDB.requestDatabase', of);
    const goods = db.objectStores.find((s) => s.name === 'goods');
    assert(db.version === 3 && db.objectStores.length === 2 && goods.autoIncrement && goods.keyPath.string === 'id', 'its shape: ' + JSON.stringify(db));
    assert(goods.indexes[0].name === 'byName' && goods.indexes[0].keyPath.string === 'name', 'an index');

    const first = c.call('IndexedDB.requestData', { ...of, indexName: '', skipCount: 1, pageSize: 2 });
    assert(first.hasMore && first.objectStoreDataEntries.map((e) => e.primaryKey.value).join() === '2,3', 'a page of it: ' + JSON.stringify(first));
    const value = first.objectStoreDataEntries[0].value;
    assert(value.preview.properties.some((p) => p.name === 'name' && p.value === 'apple'), 'an entry');
    const named = c.call('IndexedDB.requestData', { ...of, indexName: 'byName', skipCount: 0, pageSize: 10, keyRange: { lower: { type: 'string', string: 'b' }, lowerOpen: false, upperOpen: false } });
    assert(!named.hasMore && named.objectStoreDataEntries.map((e) => e.key.value).join() === 'fig,pear,plum', 'by the index: ' + JSON.stringify(named));
    const meta = c.call('IndexedDB.getMetadata', of);
    assert(meta.entriesCount === 4 && meta.keyGeneratorValue === 5, 'how many: ' + JSON.stringify(meta));

    c.call('IndexedDB.deleteObjectStoreEntries', { ...of, keyRange: { lower: { type: 'number', number: 2 }, upper: { type: 'number', number: 2 }, lowerOpen: false, upperOpen: false } });
    assert(c.call('IndexedDB.getMetadata', of).entriesCount === 3, 'one less');
    c.call('IndexedDB.clearObjectStore', of);
    assert(c.call('IndexedDB.getMetadata', of).entriesCount === 0, 'none');
    c.call('IndexedDB.deleteDatabase', of);
    assert(!c.call('IndexedDB.requestDatabaseNames', { storageKey }).databaseNames.includes('shop'), 'gone');
    assert(c.ask('IndexedDB.requestDatabase', of).error, 'and not made again by asking');
}

// ── the Cache API ──────────────────────────────────────────────────────────
{
    c.value(`caches.open('v1').then(async (k) => {
        await k.put('bro://app/a.txt', new Response('first', { headers: { 'content-type': 'text/plain' } }));
        await k.put('bro://app/b.json', new Response('{}', { status: 201 })); return 0; })`);
    const { cacheId } = c.call('CacheStorage.requestCacheNames', { storageKey }).caches.find((k) => k.cacheName === 'v1');
    const all = c.call('CacheStorage.requestEntries', { cacheId, skipCount: 0, pageSize: 50 });
    assert(all.returnCount === 2 && all.cacheDataEntries.map((e) => e.responseStatus).sort().join() === '200,201', 'its entries: ' + JSON.stringify(all));
    assert(c.call('CacheStorage.requestEntries', { cacheId, pathFilter: 'a.txt' }).returnCount === 1, 'some of them');
    const { response } = c.call('CacheStorage.requestCachedResponse', { cacheId, requestURL: 'bro://app/a.txt', requestHeaders: [] });
    assert(atob(response.body) === 'first', 'a body');
    c.call('CacheStorage.deleteEntry', { cacheId, request: 'bro://app/a.txt' });
    assert(c.value('caches.open("v1").then((k) => k.keys()).then((k) => k.length)') === 1, 'one is left');
}

// ── all of it ──────────────────────────────────────────────────────────────
{
    c.value('localStorage.setItem("k", "v"), document.cookie = "c=1", 0');
    const use = c.call('Storage.getUsageAndQuota', { origin: 'bro://app' });
    assert(use.quota > use.usage && use.usageBreakdown.some((u) => u.storageType === 'local_storage' && u.usage === 2), 'usage: ' + JSON.stringify(use));
    c.call('Storage.clearDataForOrigin', { origin: 'bro://app', storageTypes: 'cookies,local_storage' });
    assert(c.value('localStorage.length + document.cookie') === '0', 'both are empty');
    assert(c.value('caches.has("v1")') === true, 'what was not named stays');
    c.call('Storage.clearDataForStorageKey', { storageKey, storageTypes: 'all' });
    assert(c.value('caches.has("v1")') === false, 'and goes with everything');
}

c.ws.close();
served.stop();
console.log('PASS test_cdp_storage');
