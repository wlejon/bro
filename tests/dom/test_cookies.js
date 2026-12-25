// document.cookie and cookieStore over one jar (docs/cookies-api.js).
const fs = require('fs');
const path = require('path');
const settle = (promise, what) => {
    let out = null;
    promise.then((value) => { out = { value }; }, (error) => { out = { error }; });
    assert(waitUntil(() => out), what + ' settles');
    return out;
};
const get = (promise, what) => {
    const r = settle(promise, what);
    assert(!r.error, what + ': ' + (r.error && r.error.message));
    return r.value;
};
const refused = (promise, what) => {
    const r = settle(promise, what);
    assert(r.error instanceof TypeError, what + ' is a TypeError');
};
const day = 86400000;

for (const c of get(cookieStore.getAll(), 'getAll')) get(cookieStore.delete(c.name), 'delete');
assert(document.cookie === '', 'empty: ' + document.cookie);

// ---- document.cookie
document.cookie = 'a=1';
document.cookie = ' b = two words ; path=/ ; Secure';
document.cookie = 'only a value';
assert(document.cookie === 'a=1; b=two words; only a value', document.cookie);
document.cookie = 'a=2=3';
assert(document.cookie.startsWith('a=2=3; '), 'set again, in its place');
document.cookie = 'only a value; max-age=0';
document.cookie = 'elsewhere=1; path=/some/folder';
document.cookie = 'foreign=1; domain=example.com';
document.cookie = 'hidden=1; httponly';
document.cookie = 'loose=1; samesite=none';
document.cookie = '__Host-x=1; path=/';
document.cookie = '__Secure-x=1';
document.cookie = 'ctrl=\u0001';
assert(document.cookie === 'a=2=3; b=two words', 'none of these is kept: ' + document.cookie);
document.cookie = 'b=; expires=Thu, 01 Jan 1970 00:00:00 GMT';
document.cookie = 'bad=1; expires=not a date';
document.cookie = 'dated=1; expires=' + new Date(Date.now() + day).toUTCString();
document.cookie = 'gone=1; expires=Wed, 21-Oct-15 07:28:00 GMT';
assert(document.cookie === 'a=2=3; bad=1; dated=1', document.cookie);

// ---- what lasts is on disk
const kept = path.join(bro.appDir, '.cookies.json');
assert(fs.existsSync(kept), 'the file is beside the storage: ' + kept);
const onDisk = fs.readFileSync(kept, 'utf-8');
assert(onDisk.includes('dated') && !onDisk.includes('bad'), 'only what outlives the run: ' + onDisk);

// ---- cookieStore
assert(cookieStore instanceof CookieStore && cookieStore instanceof EventTarget, 'cookieStore');
assert(get(cookieStore.get('a'), 'get').value === '2=3', 'the same jar');
assert(get(cookieStore.get('nope'), 'get') === null, 'none');
get(cookieStore.set('s', 'v'), 'set');
get(cookieStore.set({ name: 'later', value: 'x', maxAge: 60 }), 'set with options');
assert(document.cookie.includes('s=v') && document.cookie.includes('later=x'), document.cookie);
assert(get(cookieStore.getAll({ name: 's' }), 'getAll').length === 1, 'by name');
get(cookieStore.delete('s'), 'delete');
assert(!document.cookie.includes('s=v'), 'deleted');
refused(cookieStore.set('x', 'a;b'), 'a semicolon');
refused(cookieStore.set('x=y', 'a'), "'=' in a name");
refused(cookieStore.set('', ''), 'nothing at all');
refused(cookieStore.set({ name: 'x', value: '1', domain: 'example.com' }), 'a foreign domain');
refused(cookieStore.set({ name: 'x', value: '1', path: 'relative' }), 'a relative path');
refused(cookieStore.set({ name: 'x', value: '1', expires: 1, maxAge: 1 }), 'both expiries');
refused(cookieStore.set({ name: '__Host-x', value: '1', path: '/a' }), "__Host-'s path");
refused(cookieStore.set({ name: 'x' }), 'no value');
refused(cookieStore.set('x', 'v'.repeat(5000)), 'too long');
refused(cookieStore.get(), 'get of nothing');
refused(cookieStore.get({ url: 'https://example.com/' }), 'another URL');

// ---- change
const heard = [];
const hear = (e) => heard.push(e);
cookieStore.addEventListener('change', hear);
document.cookie = 'told=1';
document.cookie = 'told=; max-age=0';
document.cookie = 'told=; max-age=0';  // there is none now
assert(heard.length === 0, 'the event is a task of its own');
assert(waitUntil(() => heard.length >= 2), 'both changes are told');
flush();
assert(heard.length === 2 && heard[0] instanceof CookieChangeEvent, 'once each: ' + heard.length);
assert(heard[0].changed[0].name === 'told' && heard[0].changed[0].value === '1' && !heard[0].deleted.length, 'set');
assert(heard[1].deleted[0].name === 'told' && !heard[1].changed.length, 'deleted');
cookieStore.removeEventListener('change', hear);

const made = new CookieChangeEvent('change', { changed: [{ name: 'n', value: 'v' }] });
assert(made.changed[0].name === 'n' && Object.isFrozen(made.changed) && made.deleted.length === 0, 'made by hand');

for (const c of get(cookieStore.getAll(), 'getAll')) get(cookieStore.delete(c.name), 'delete');
get(cookieStore.delete({ name: 'elsewhere', path: '/some/folder' }), 'delete');
assert(document.cookie === '', 'all gone: ' + document.cookie);
assert(!fs.readFileSync(kept, 'utf-8').includes('dated'), 'from the disk too');
console.log('cookies ok');
