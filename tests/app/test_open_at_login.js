// bro.app.setOpenAtLogin (the OS starts the app at sign-in) and
// bro.window.hide / show, which such an app that waits in the tray lives by.
// Headless, the OS is told nothing.

assert(bro.app.opensAtLogin === false && bro.app.openedAtLogin === false, 'not asked for, and not how this began');
bro.app.setOpenAtLogin(true, { hidden: true });
assert(bro.app.opensAtLogin === true, 'asked for');
bro.app.setOpenAtLogin(false);
assert(bro.app.opensAtLogin === false, 'and taken back');

const seen = [];
document.addEventListener('visibilitychange', () => seen.push(document.hidden));
bro.window.hide();
assert(document.hidden && document.visibilityState === 'hidden', 'hidden');
bro.window.hide();
bro.window.show();
assert(!document.hidden, 'shown');
assert(seen.join() === 'true,false', 'told once each: ' + seen);
