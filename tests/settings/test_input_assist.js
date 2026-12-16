// The viewer's input settings over every app (engine/input_assist.h): slow,
// bounce and sticky keys, the engine's key repeat, swapped mouse buttons,
// motion sensitivity and inversion, scroll inversion, the stick deadzone,
// curve, inversion and swap, swapped confirm, the pad's labels, and actions
// a press toggles. The page sees the keys, text, buttons and sticks as the
// settings shape them, with nothing of its own to do.

bro.settings.reset('input', { scope: 'both' });
document.body.innerHTML = '<input id="t" style="width:200px">';
const field = document.getElementById('t');
field.focus();
flush();

const keys = [];
document.addEventListener('keydown', (e) => keys.push({ key: e.key, shift: e.shiftKey, repeat: e.repeat }));
const set = (k, v) => { bro.settings.set(k, v); flush(); };
const clear = () => { keys.length = 0; field.value = ''; };
const tap = (k, text) => { keyDown(k); if (text) textInput(text); keyUp(k); };

// ---- slow keys: a key counts once held long enough -------------------------
set('input.keyboard.slowKeysMs', 200);
clear();
keyDown('KeyA'); textInput('a');
advanceTime(100);
assert(keys.length === 0, 'a slow key held 100 ms is not yet a key: ' + JSON.stringify(keys));
keyUp('KeyA');
advanceTime(300);
assert(keys.length === 0 && field.value === '', 'let go early, it never counted: ' + field.value);
keyDown('KeyB'); textInput('b');
advanceTime(250);
assert(keys.length === 1 && keys[0].key === 'b', 'held past 200 ms it counts: ' + JSON.stringify(keys));
assert(field.value === 'b', 'and types its text: ' + field.value);
keyUp('KeyB');
set('input.keyboard.slowKeysMs', 0);

// ---- bounce keys: the same key again soon after is ignored -----------------
set('input.keyboard.bounceKeysMs', 300);
clear();
tap('KeyC', 'c');
tap('KeyC', 'c');
assert(field.value === 'c', 'the bounce is ignored: ' + field.value);
advanceTime(400);
tap('KeyC', 'c');
assert(field.value === 'cc', 'a press after the window counts: ' + field.value);
tap('KeyD', 'd');
assert(field.value === 'ccd', 'another key is not held back: ' + field.value);
set('input.keyboard.bounceKeysMs', 0);

// ---- sticky keys: a modifier alone holds for the next key; twice locks ----
set('input.keyboard.stickyKeys', true);
clear();
tap('ShiftLeft');
assert(bro.settings.getUser('input').hasOwnProperty('input.keyboard.stickyKeys'), 'set');
tap('KeyE', 'e');
tap('KeyF', 'f');
const e1 = keys.find((k) => k.key === 'E');
assert(e1 && e1.shift, 'the next key is shifted: ' + JSON.stringify(keys));
assert(keys.some((k) => k.key === 'f' && !k.shift), 'the one after is not');
assert(field.value === 'Ef', 'and types the shifted character: ' + field.value);
clear();
tap('ShiftLeft'); tap('ShiftLeft');
tap('KeyG', 'g'); tap('KeyH', 'h');
assert(field.value === 'GH', 'twice locks it: ' + field.value);
tap('ShiftLeft');
tap('KeyI', 'i');
assert(field.value === 'GHi', 'a third time lets go: ' + field.value);
clear();
keyDown('ShiftLeft'); tap('KeyJ', 'J'); keyUp('ShiftLeft');
tap('KeyK', 'k');
assert(field.value === 'Jk', 'a modifier held through a key is an ordinary chord: ' + field.value);
set('input.keyboard.stickyKeys', false);

// ---- key repeat: the engine's own delay and rate ---------------------------
set('input.keyboard.repeatDelayMs', 300);
set('input.keyboard.repeatRate', 20);
clear();
keyDown('KeyX'); textInput('x');
keyDown('KeyX', 0, 0, true); textInput('x');   // the system's repeat: dropped
assert(field.value === 'x', "the system's repeat is set aside: " + field.value);
advanceTime(250);
assert(field.value === 'x', 'nothing before the delay: ' + field.value);
advanceTime(250);   // 500 ms: repeats at 300, 350, 400, 450, 500
keyUp('KeyX');
const reps = keys.filter((k) => k.repeat).length;
assert(reps >= 4 && reps <= 6, 'repeats at 20 a second after 300 ms: ' + reps);
assert(field.value.length === reps + 1, 'each repeat types again: ' + field.value);
set('input.keyboard.repeatDelayMs', 0);
set('input.keyboard.repeatRate', 0);
set('input.keyboard.repeat', false);
clear();
keyDown('KeyY'); textInput('y');
keyDown('KeyY', 0, 0, true); textInput('y');
advanceTime(800);
keyUp('KeyY');
assert(field.value === 'y' && !keys.some((k) => k.repeat), 'repeat off: a held key types once: ' + field.value);
set('input.keyboard.repeat', true);
clear();
keyDown('KeyZ'); textInput('z');
keyDown('KeyZ', 0, 0, true); textInput('z');
keyUp('KeyZ');
assert(field.value === 'zz', "with every keyboard setting off the system's repeat passes: " + field.value);

// ---- mouse: swapped buttons, sensitivity, inverted motion and scroll ------
const btns = [];
document.addEventListener('mousedown', (e) => btns.push(e.button));
set('input.mouse.swapButtons', true);
mouseDown(50, 50, 0); mouseUp(50, 50, 0);
assert(btns[0] === 2, 'the left button is the right: ' + btns[0]);
set('input.mouse.swapButtons', false);
mouseDown(50, 50, 0); mouseUp(50, 50, 0);
assert(btns[1] === 0, 'and back: ' + btns[1]);

const moves = [];
document.addEventListener('mousemove', (e) => moves.push([e.movementX, e.movementY]));
set('input.mouse.sensitivity', 2);
set('input.mouse.invertY', true);
mouseMoveBy(10, 5);
const mv = moves[moves.length - 1];
assert(mv && mv[0] === 20 && mv[1] === -10, 'motion doubled and Y inverted: ' + JSON.stringify(mv));
set('input.mouse.sensitivity', 1);
set('input.mouse.invertY', false);

const wheels = [];
document.addEventListener('wheel', (e) => wheels.push(e.deltaY));
wheel(50, 50, 100);
set('input.scroll.invert', true);
wheel(50, 50, 100);
assert(wheels.length === 2 && Math.sign(wheels[0]) === -Math.sign(wheels[1]), 'scrolling inverted: ' + JSON.stringify(wheels));
set('input.scroll.invert', false);

// ---- gamepad: deadzone, curve, inversion, swaps, labels -------------------
const pad = gamepadConnect('DualSense Wireless Controller');
const axes = () => navigator.getGamepads()[pad].axes;
const near = (a, b) => Math.abs(a - b) < 1e-4;
assert(navigator.getGamepads()[pad].labels === 'playstation', 'labels follow the pad: ' + navigator.getGamepads()[pad].labels);
set('input.gamepad.labels', 'nintendo');
assert(navigator.getGamepads()[pad].labels === 'nintendo', 'or the viewer');
set('input.gamepad.labels', 'auto');

gamepadAxis(pad, 'leftx', 0.15);
assert(near(axes()[0], 0.15), 'as the pad reports it by default: ' + axes()[0]);
set('input.gamepad.deadzone', 0.2);
assert(axes()[0] === 0, 'inside the deadzone the stick rests (reshaped at once): ' + axes()[0]);
gamepadAxis(pad, 'leftx', 0.6);
assert(near(axes()[0], 0.5), 'past it the rest is rescaled: ' + axes()[0]);
set('input.gamepad.curve', 2);
assert(near(axes()[0], 0.25), 'and curved: ' + axes()[0]);
set('input.gamepad.curve', 1);
set('input.gamepad.deadzone', 0);
gamepadAxis(pad, 'leftx', 0);

gamepadAxis(pad, 'lefty', 0.5);
set('input.gamepad.invertLeftY', true);
assert(near(axes()[1], -0.5), 'left Y inverted: ' + axes()[1]);
set('input.gamepad.invertLeftY', false);
set('input.gamepad.swapSticks', true);
assert(near(axes()[3], 0.5) && axes()[1] === 0, 'the sticks swapped: ' + JSON.stringify(axes()));
set('input.gamepad.swapSticks', false);
gamepadAxis(pad, 'lefty', 0);

set('input.gamepad.swapConfirm', true);
gamepadButton(pad, 'south', true);
let b = navigator.getGamepads()[pad].buttons;
assert(b[1].pressed && !b[0].pressed, 'south arrives as east');
gamepadButton(pad, 'south', false);
set('input.gamepad.swapConfirm', false);

// ---- actions a press toggles -----------------------------------------------
const acts = [];
document.addEventListener('action', (e) => acts.push(e.detail.action + ':' + e.detail.phase));
bro.settings.defineAction('sprint', ['q']);
set('input.actions.toggle', 'sprint, crouch');
tap('KeyQ');
assert(bro.settings.isActionPressed('sprint') && bro.settings.getActionStrength('sprint') === 1, 'one press turns it on');
assert(acts.join() === 'sprint:down', 'one down, the release unseen: ' + acts.join());
tap('KeyQ');
assert(!bro.settings.isActionPressed('sprint'), 'the next turns it off');
assert(acts.join() === 'sprint:down,sprint:up', 'then the up: ' + acts.join());
tap('KeyQ');
set('input.actions.toggle', '');
assert(!bro.settings.isActionPressed('sprint') && acts[acts.length - 1] === 'sprint:up',
       'no longer toggled, an action left on lets go: ' + acts.join());
keyDown('KeyQ');
assert(bro.settings.isActionPressed('sprint'), 'held again as before');
keyUp('KeyQ');

gamepadDisconnect(pad);
bro.settings.reset('input', { scope: 'both' });
