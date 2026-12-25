// A page's scripts and stylesheets are what an HTML parser finds
// (page_source.cpp): page_source_child leaves its quotes out, and has scripts in
// a comment, a template and a data block, which do not run.
const f = document.createElement('iframe'); f.src = 'page_source_child'; document.body.append(f); flush();
const ran = () => [...(f.contentWindow?.ran ?? [])];
assert(waitUntil(() => ran().length >= 3), 'three scripts ran: ' + ran()); advanceTime(50);
assert(ran().toSorted().join('|') === 'classic|inline rgb(1, 2, 3) rgb(4, 5, 6)|module', 'and no other: ' + ran());

// An app's own storage takes no permission.
const name = 'page_source_test', done = await new Promise((resolve) => {
    const r = indexedDB.open(name, 1);
    r.onupgradeneeded = () => r.result.createObjectStore('s');
    r.onerror = () => resolve('error ' + r.error);
    r.onsuccess = () => { const p = r.result.transaction('s', 'readwrite').objectStore('s').put('v', 'k'); p.onsuccess = () => { r.result.close(); resolve('put'); }; p.onerror = () => resolve('error ' + p.error); };
});
assert(done === 'put', 'IndexedDB: ' + done);
await new Promise((resolve) => { const r = indexedDB.deleteDatabase(name); r.onsuccess = r.onerror = resolve; });
console.log('page source ok');
