// End-to-end test for bro.timeline deep upgrades:
//   1. Persistent on-disk bro::cas::Store backing (reopening storePath in a fresh
//      Timeline restores all branches, commits, and blobs across sessions!)
//   2. Native DOM subtree + form-control tracking (`trackDom`)
//   3. Dynamic entity spawn/destroy/modify tracking (`trackEntities`) + structural diff

assert(bro.timeline && bro.timeline.available === true, 'bro.timeline must be available');

// ---- Setup DOM form subtree + dynamic entity registry ----
document.body.innerHTML = '';
const panel = document.createElement('div');
panel.id = 'editor-panel';
panel.innerHTML = `
  <h2 id="title">Draft v1</h2>
  <input id="name-in" type="text" value="Alice" />
  <input id="flag-in" type="checkbox" />
`;
document.body.appendChild(panel);
const nameIn = panel.querySelector('#name-in');
const flagIn = panel.querySelector('#flag-in');
flagIn.checked = true;

const entities = new Map([
    ['hero', { x: 10, hp: 100 }],
    ['goblin', { x: 25, hp: 40 }],
]);

const storeDir = bro.app.cacheDir + '/test_timeline_cas_' + Date.now();
const tl1 = bro.timeline.create({ storePath: storeDir, verifyOnRead: true });
assert(tl1.stats().persistent === true, 'timeline with storePath must report persistent: true');

const entHooks = {
    list: () => Array.from(entities.keys()),
    serialize: (id) => entities.get(id),
    spawn: (id, data) => { entities.set(id, data); },
    destroy: (id) => { entities.delete(id); },
    restore: (id, data) => { entities.set(id, data); },
};

tl1.trackDom('ui', panel)
   .trackEntities('actors', entHooks);

const h0 = tl1.checkpoint('initial');

// Mutate DOM structure + form values + spawn/destroy/modify entities!
panel.querySelector('#title').textContent = 'Published v2';
nameIn.value = 'Bob';
flagIn.checked = false;
entities.delete('goblin');
entities.get('hero').hp = 55;
entities.set('dragon', { x: 99, hp: 900 });

const h1 = tl1.checkpoint('after-battle');
const diff = tl1.diff(h0, h1);
assert(diff.tracks.ui.changed === true, 'DOM track must report changed');
assert(diff.tracks.actors.changed === true, 'entities track must report changed');
assert(diff.tracks.actors.spawned.includes('dragon'), `expected dragon spawned: ${JSON.stringify(diff.tracks.actors)}`);
assert(diff.tracks.actors.destroyed.includes('goblin'), `expected goblin destroyed: ${JSON.stringify(diff.tracks.actors)}`);
assert(diff.tracks.actors.modified.includes('hero'), `expected hero modified: ${JSON.stringify(diff.tracks.actors)}`);

// ---- Open a BRAND NEW Timeline handle from the SAME on-disk CAS store! ----
const tl2 = bro.timeline.create({ storePath: storeDir, verifyOnRead: true });
assert(tl2.stats().persistent === true && tl2.stats().commits >= 2,
    `fresh timeline should reload persisted commits from disk: ${JSON.stringify(tl2.stats())}`);
assert(tl2.head().hash === h1, `fresh timeline head mismatch: ${tl2.head().hash} vs ${h1}`);

tl2.trackDom('ui', panel)
   .trackEntities('actors', entHooks);

// Restore h0 from disk via fresh tl2!
tl2.restore(h0);
assert(panel.querySelector('#title').textContent === 'Draft v1', 'DOM innerHTML not restored from disk');
assert(panel.querySelector('#name-in').value === 'Alice', `input.value not restored: ${panel.querySelector('#name-in').value}`);
assert(panel.querySelector('#flag-in').checked === true, 'checkbox.checked not restored');
assert(entities.has('goblin') && !entities.has('dragon') && entities.get('hero').hp === 100,
    `dynamic entities not restored from disk: ${JSON.stringify(Array.from(entities.entries()))}`);

// Roll forward to h1 from disk!
tl2.restore(h1);
assert(panel.querySelector('#title').textContent === 'Published v2', 'DOM forward restore failed');
assert(panel.querySelector('#name-in').value === 'Bob' && panel.querySelector('#flag-in').checked === false,
    'form controls forward restore failed');
assert(!entities.has('goblin') && entities.has('dragon') && entities.get('hero').hp === 55,
    'dynamic entities forward restore failed');

console.log(`PASS test_timeline_persistent_dom: persistedCommits=${tl2.stats().commits}, spawned=${JSON.stringify(diff.tracks.actors.spawned)}, destroyed=${JSON.stringify(diff.tracks.actors.destroyed)}`);
