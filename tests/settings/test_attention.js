// Attention (engine/viewer_style.h attention.*):
//   - the app in the background plays at the viewer's background volume
//   - attention.pauseInBackground stops its clock while unfocused, unless
//     the app keeps its own pace
//   - notifications off, silent or quiet; flashing refused; beeps quiet

bro.settings.reset('attention', { scope: 'both' });
const W = __host.window;
const gain = () => __host.audioMasterGain();
const g0 = gain();
assert(g0 > 0, 'audio running (' + g0 + ')');

// Background volume.
bro.settings.set('attention.backgroundVolume', 0.25);
assert(Math.abs(gain() - g0) < 1e-6, 'in front, the full volume');
W.simulateFocus(false);
assert(Math.abs(gain() - g0 * 0.25) < 1e-4, 'behind, a quarter (' + gain() + ')');
W.simulateFocus(true);
assert(Math.abs(gain() - g0) < 1e-6, 'back in front');

// Pause in the background.
bro.settings.set('attention.pauseInBackground', true);
let t = bro.time.now;
advanceTime(100);
assert(bro.time.now - t > 50, 'runs in front');
W.simulateFocus(false);
t = bro.time.now;
advanceTime(100);
assert(bro.time.now === t, 'stopped behind (' + (bro.time.now - t) + ')');
bro.time.followsViewer = false;
t = bro.time.now;
advanceTime(100);
assert(bro.time.now - t > 50, 'an app keeping its own pace runs on');
bro.time.followsViewer = true;
W.simulateFocus(true);
t = bro.time.now;
advanceTime(100);
assert(bro.time.now - t > 50, 'runs again in front');

// Notifications.
W.clearNotifications();
assert(bro.window.notify('A', 'shown') > 0 && W.getNotificationCount() === 1, 'shown by default');
bro.settings.set('attention.notifications', 'off');
assert(bro.window.notify('B', 'hidden') === 0 && W.getNotificationCount() === 1, 'not shown when off');
bro.settings.set('attention.notifications', 'all');
bro.settings.set('attention.quiet', true);
bro.settings.set('attention.quietUntil', Date.now() + 60000);
assert(bro.window.notify('C', 'quiet') === 0, 'not shown while quiet');
assert(bro.window.flash(true) === false, 'no flashing while quiet');
W.resetBeepCount();
bro.window.beep();
assert(W.getBeepCount() === 0, 'no beep while quiet');
bro.settings.set('attention.quietUntil', Date.now() - 1000);
assert(bro.window.notify('D', 'after') > 0, 'quiet ends at its time');
bro.settings.set('attention.quiet', false);
bro.settings.set('attention.flash', 'never');
assert(bro.window.flash(true) === false, 'flashing refused');
assert(bro.window.flash(false) !== undefined, 'turning a flash off still goes');
bro.settings.set('attention.flash', 'allow');
assert(bro.window.flash(true) === true, 'flashing allowed again');
bro.window.flash(false);

bro.settings.reset('attention', { scope: 'both' });
console.log('PASS');
