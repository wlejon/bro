// Flash reduction (graphics.comfort.flashes, the presenter's flash pass): a
// screen that turns white at once comes out dim and brightens to white over
// the next frames, a still screen is untouched, and an app's policy cannot
// turn it off. The viewer's speed (time.speed) scales the app's clock unless
// the app keeps its own pace (bro.time.followsViewer).

document.body.style.margin = '0';
document.body.style.background = 'rgb(0, 0, 0)';
flush();
const fmt = (p) => `${p.r},${p.g},${p.b}`;
function px() { advanceTime(16); return getPixel(40, 40); }

bro.settings.reset('graphics', { scope: 'both' });
bro.settings.reset('time', { scope: 'both' });
assert(bro.settings.get('graphics.comfort.flashes') === 'off', 'headless starts with flash reduction off');
document.body.style.background = 'rgb(255, 255, 255)';
let p = px();
assert(p.r === 255, 'off, a white screen is white at once: ' + fmt(p));

bro.settings.set('graphics.comfort.flashes', 'strong');
bro.video.output.allow(false);
document.body.style.background = 'rgb(0, 0, 0)';
p = px();
assert(p.r === 0, 'black: ' + fmt(p));
p = px();
document.body.style.background = 'rgb(255, 255, 255)';
p = px();
assert(p.r < 128, 'a black screen turned white comes out dim, whatever the app allows: ' + fmt(p));
const first = p.r;
assert(waitUntil(() => px().r === 255), 'and brightens to white');
p = px();
assert(p.r === 255 && first < 255, 'a still screen is untouched: ' + fmt(p));
document.body.style.background = 'rgb(0, 0, 0)';
p = px();
assert(p.r === 0, 'darkening is let through at once: ' + fmt(p));
bro.video.output.allow(true);
bro.settings.reset('graphics', { scope: 'both' });

// The viewer's speed.
const t0 = bro.time.now;
advanceTime(100);
assert(Math.abs(bro.time.now - t0 - 100) < 0.01, 'at the app\'s pace: ' + (bro.time.now - t0));
bro.settings.set('time.speed', 0.5);
flush();
assert(bro.time.viewerScale === 0.5, 'the viewer\'s speed: ' + bro.time.viewerScale);
const t1 = bro.time.now;
advanceTime(100);
assert(Math.abs(bro.time.now - t1 - 50) < 0.01, 'half speed: ' + (bro.time.now - t1));
bro.time.scale = 2;
const t2 = bro.time.now;
advanceTime(100);
assert(Math.abs(bro.time.now - t2 - 100) < 0.01, "over the app's own scale: " + (bro.time.now - t2));
bro.time.scale = 1;
bro.time.followsViewer = false;
assert(!__bro.settingsUI.followsViewerSpeed(), 'the panel sees the app keeps its pace');
const t3 = bro.time.now;
advanceTime(100);
assert(Math.abs(bro.time.now - t3 - 100) < 0.01, 'an app that keeps its own pace: ' + (bro.time.now - t3));
bro.time.followsViewer = true;
bro.settings.reset('time', { scope: 'both' });
