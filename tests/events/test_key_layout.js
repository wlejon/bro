// KeyboardEvent.key is the character the keyboard layout has on the key, dead
// keys and AltGr included, while `code` names the key's place;
// navigator.keyboard.getLayoutMap() tells a page the layout.

var log = [];
document.addEventListener('keydown', function (e) { log.push(e); });
document.addEventListener('keyup', function (e) { log.push(e); });
function press(code, held) {
    log = [];
    keyDown(code, held || {});
    keyUp(code, held || {});
    assert(log.length === 2, code + ' is pressed and released');
    assert(log[0].code === code && log[1].code === code, code + ' stays its place: ' + log[0].code);
    assert(log[0].key === log[1].key, code + ' is one key going down and up');
    return log[0];
}
function key(code, held, want) {
    var got = press(code, held).key;
    assert(got === want, code + ' ' + JSON.stringify(held) + ' is ' + want + ', got ' + got);
}

async function run() {
    // --- US-QWERTY, a headless run's own ----------------------------------------
    key('KeyQ', {}, 'q');
    key('KeyQ', { shiftKey: true }, 'Q');
    key('Digit2', { shiftKey: true }, '@');
    var map = await navigator.keyboard.getLayoutMap();
    assert(map.get('KeyQ') === 'q' && map.get('Slash') === '/', 'the US layout');

    // --- a French keyboard --------------------------------------------------------
    keyboardLayout({
        KeyQ: ['a', 'A'],
        KeyA: ['q', 'Q'],
        KeyE: ['e', 'E', '€'],
        Digit2: ['é', '2', '~'],
        BracketLeft: ['dead:^', 'dead:¨'],
        Semicolon: ['m', 'M'],
    });
    key('KeyQ', {}, 'a');
    key('KeyQ', { shiftKey: true }, 'A');
    key('KeyQ', { capsLock: true }, 'A');
    key('KeyQ', { capsLock: true, shiftKey: true }, 'a');
    key('KeyQ', { ctrlKey: true }, 'a');
    assert(press('KeyQ').keyCode === 65, 'keyCode follows the letter');
    key('Digit2', {}, 'é');
    key('Digit2', { shiftKey: true }, '2');
    key('Digit2', { altGraph: true }, '~');
    key('Digit2', { capsLock: true }, 'é');
    assert(press('Digit2').keyCode === 50, 'and the place of any other');
    key('KeyE', { altGraph: true }, '€');
    key('KeyQ', { altGraph: true }, 'a');
    key('BracketLeft', {}, 'Dead');
    key('BracketLeft', { shiftKey: true }, 'Dead');
    key('KeyW', {}, 'w');
    key('Enter', {}, 'Enter');
    key('ArrowLeft', {}, 'ArrowLeft');

    var e = press('KeyE', { altGraph: true });
    assert(e.getModifierState('AltGraph') && !e.getModifierState('CapsLock') && !e.altKey, 'AltGr is not Alt');
    e = press('KeyE', { capsLock: true });
    assert(e.getModifierState('CapsLock') && !e.getModifierState('AltGraph'), 'Caps Lock');

    // --- navigator.keyboard -------------------------------------------------------
    assert(navigator.keyboard instanceof Keyboard, 'navigator.keyboard is a Keyboard');
    map = await navigator.keyboard.getLayoutMap();
    assert(map instanceof KeyboardLayoutMap, 'a KeyboardLayoutMap');
    assert(map.get('KeyQ') === 'a' && map.get('Digit2') === 'é' && map.get('KeyW') === 'w', 'the French layout');
    assert(map.get('BracketLeft') === '^', 'a dead key is its accent');
    assert(map.has('KeyQ') && !map.has('Enter') && map.get('Enter') === undefined, 'only keys that write');
    assert(map.size === Array.from(map).length && map.size >= 47, 'every one of them: ' + map.size);
    assert(Array.from(map.keys()).indexOf('KeyA') >= 0 && Array.from(map.values()).indexOf('q') >= 0, 'keys and values');
    var seen = 0;
    map.forEach(function (character, code, of) { if (of === map && map.get(code) === character) seen++; });
    assert(seen === map.size, 'forEach');
    assert(map.set === undefined, 'it cannot be changed');
    var threw = false;
    try { new KeyboardLayoutMap(); } catch (err) { threw = err instanceof TypeError; }
    assert(threw, 'or made by a page');

    // --- a Russian keyboard: the key is the letter, for all shortcuts look at -----
    keyboardLayout({ KeyF: ['а', 'А'] });
    key('KeyF', {}, 'а');
    key('KeyF', { shiftKey: true }, 'А');
    assert(press('KeyF').keyCode === 70, 'keyCode is the Latin letter in its place');

    keyboardLayout();
    key('KeyQ', {}, 'q');
}
await run();
