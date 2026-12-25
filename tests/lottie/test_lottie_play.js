// bro.lottie's facts, edits, players and element.

const eq = (got, want, what) => assert(got === want, `${what}: ${got}, not ${want}`);
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
const fails = (fn, text, what) => {
    let e = null;
    try { fn(); } catch (x) { e = x; }
    assert(e !== null && String(e.message).includes(text), `${what}: ${e === null ? 'nothing thrown' : e.message}`);
};

const still = (k) => ({ a: 0, k });
const place = () => ({ a: still([0, 0]), p: still([0, 0]), s: still([100, 100]), r: still(0), o: still(100) });
const box = (nm, x, c) => ({ ty: 'gr', nm, it: [{ ty: 'rc', p: still([x + 25, 50]), s: still([50, 100]), r: still(0) },
    { ty: 'fl', nm: 'Fill', c: still(c), o: still(100), r: 1 }, { ty: 'tr', ...place() }] });
const data = {
    v: '5.9.0', nm: 'Two boxes', fr: 50, ip: 10, op: 60, w: 100, h: 100,
    markers: [{ cm: 'intro', tm: 10, dr: 20 }, { cm: 'rest', tm: 30, dr: 0 }],
    layers: [{ ty: 4, nm: 'Icon', ip: 0, op: 100, st: 0, sr: 1, ks: place(), shapes: [box('Left', 0, [1, 0, 0, 1]), box('Right', 50, [0, 1, 0, 1])] }],
};

// ---- facts

const a = bro.lottie.open(data);
eq(a.name, 'Two boxes', 'name');
eq(a.frameRate, 50, 'frameRate');
eq(a.totalFrames, 50, 'totalFrames');
eq(a.duration, 1, 'duration');
eq(a.layers.join(), 'Icon', 'layers');
eq(JSON.stringify(a.markers), '[{"name":"intro","start":0,"duration":20},{"name":"rest","start":20,"duration":0}]', 'markers counted from 0');
eq(a.unsupported.length, 0, 'nothing it cannot draw');
const parts = a.parts();
eq(parts.map((p) => p.path.join('/') + ' ' + p.kind + ' ' + p.colors).join('; '),
    'Icon/Left/Fill fill #ff0000; Icon/Right/Fill fill #00ff00', 'parts');
eq(bro.lottie.open(JSON.stringify(data)).totalFrames, 50, 'from text');
eq(bro.lottie.open(new TextEncoder().encode(JSON.stringify(data))).totalFrames, 50, 'from bytes');

fails(() => bro.lottie.open('{"v": 1}'), 'no layers', 'no animation');
fails(() => bro.lottie.open('{nonsense'), 'bro.lottie', 'no JSON');
fails(() => bro.lottie.open('no such file.json'), 'no such file.json', 'no file');

const odd = JSON.parse(JSON.stringify(data));
odd.layers[0].ks.r = { a: 0, k: 0, x: 'var $bm_rt = time;' };
odd.layers[0].ddd = 1;
odd.layers.push({ ty: 6, nm: 'Music', ip: 0, op: 1, ks: place() });
const said = bro.lottie.open(odd).unsupported.join('\n');
assert(/expressions/.test(said) && /3D/.test(said) && /sound/.test(said), `what is not drawn is said: ${said}`);

// A .lottie file
const file = bro.zip.pack({
    'manifest.json': JSON.stringify({ version: '1', animations: [{ id: 'one' }, { id: 'two' }] }),
    'animations/one.json': JSON.stringify(data),
    'animations/two.json': JSON.stringify({ ...data, nm: 'Second' }),
});
const packed = bro.lottie.open(file);
eq(packed.animations.join(), 'one,two', 'its animations');
eq(packed.name, 'Two boxes', 'the first one');
eq(bro.lottie.open(file, { animation: 'two' }).name, 'Second', 'the one asked for');
fails(() => bro.lottie.open(file, { animation: 'three' }), 'three', 'one that is not in it');

// ---- edits

document.body.innerHTML = '';
const canvas = document.createElement('canvas');
canvas.width = canvas.height = 100;
document.body.appendChild(canvas);
const ctx = canvas.getContext('2d');
const at = (x) => [...ctx.getImageData(x, 50, 1, 1).data].join();
const show = (animation, frame = 0) => {
    ctx.clearRect(0, 0, 100, 100);
    animation.draw(ctx, frame);
};
const other = a.clone();
eq(a.setColor('Left', '#0000ff'), 1, 'setColor');
eq(a.setColor('Icon/*', 'white', 'stroke'), 0, 'no strokes there');
eq(a.setColor('Elsewhere', 'white'), 0, 'no such name');
show(a);
eq(at(25), '0,0,255,255', 'the colour set');
eq(at(75), '0,255,0,255', 'the other as it was');
show(other);
eq(at(25), '255,0,0,255', 'a clone has its own');
eq(other.swapColor('#00ff00', '#ffffff'), 1, 'swapColor');
show(other);
eq(at(75), '255,255,255,255', 'the colour swapped');
eq(other.hide('Icon/Left'), 1, 'hide');
show(other);
eq(at(25), '0,0,0,0', 'a group hidden');
other.show('Icon/Left');
show(other);
eq(at(25), '255,0,0,255', 'and shown');
eq(other.hide(''), 1, 'every layer');
show(other);
eq(at(75), '0,0,0,0', 'all of it hidden');
fails(() => a.setColor('', 'no colour'), 'no colour', 'a colour that is none');

// ---- players

const heard = [];
const player = a.play(canvas, { loop: 1 });
player.on('loop', (n) => heard.push('loop ' + n));
player.on('complete', () => heard.push('complete'));
assert(!player.paused, 'playing');
near(player.duration, 1, 1e-9, 'duration');
advanceTime(520);
near(player.currentFrame, 25, 2, 'half a second on');
eq(at(25), '0,0,255,255', 'drawn on the canvas');
assert(waitUntil(() => heard.length === 1), 'it loops');
eq(heard.join(), 'loop 1', 'once');
assert(waitUntil(() => player.paused), 'and ends');
eq(heard.join(), 'loop 1,complete', 'complete');
eq(player.currentFrame, 50, 'at its end');

player.speed = 2;
player.playSegment('intro', false);
eq(player.segment.join(), '0,20', "a marker's frames");
advanceTime(112);
assert(player.currentFrame > 5 && player.currentFrame <= 20, `twice as fast: ${player.currentFrame}`);
assert(waitUntil(() => player.paused), 'the segment ends');
eq(player.currentFrame, 20, 'at the end of the segment');
player.seek('rest');
eq(player.currentFrame, 20, 'seek to a marker');
player.segment = [5, 15];
eq(player.stop().currentFrame, 5, 'stop');
player.speed = -1;
eq(player.stop().currentFrame, 15, 'backwards it starts at the end');
player.play();
assert(waitUntil(() => player.paused) && player.currentFrame === 5, 'and ends at the start');
fails(() => player.playSegment('nowhere'), "no marker 'nowhere'", 'no such marker');
player.close();

// In an element it has a canvas of its own.
const holder = document.createElement('div');
holder.style.cssText = 'width:80px;height:40px';
document.body.appendChild(holder);
flush();
const inside = a.play(holder, { autoplay: false });
assert(holder.contains(inside.canvas) && inside.paused, 'a canvas in the element');
assert(waitUntil(() => inside.canvas.width === Math.round(80 * devicePixelRatio)), `as wide as it: ${inside.canvas.width}`);
inside.close();
eq(holder.childElementCount, 0, 'and gone with it');

// ---- <bro-lottie>

const el = document.createElement('bro-lottie');
const events = [];
for (const type of ['load', 'error', 'complete']) el.addEventListener(type, (e) => events.push(type + (e.message ? ' ' + e.message : '')));
el.setAttribute('src', JSON.stringify(data));
el.setAttribute('autoplay', '');
document.body.appendChild(el);
assert(waitUntil(() => events.length > 0), 'something happens');
eq(events[0], 'load', 'load');
eq(el.animation.totalFrames, 50, 'its animation');
flush();
eq(el.getBoundingClientRect().width, 100, "the file's width");
assert(waitUntil(() => events.includes('complete')), 'played to its end');
el.seek(10);
eq(el.player.currentFrame, 10, 'seek');
el.setAttribute('src', 'no such file.json');
assert(waitUntil(() => events.length === 3), 'and fails');
assert(events[2].startsWith('error') && events[2].includes('no such file.json'), events[2]);
el.remove();
