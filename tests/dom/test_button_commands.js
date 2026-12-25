// command, commandfor and popovertarget: the properties, which commands an
// element hears of, `source` in shadow trees; and focus() on a label.
const threw = (f) => { try { f(); return ''; } catch (e) { return e.name; } };
document.body.innerHTML = '<div id=host></div><div id=t></div><div id=p popover>p</div><dialog id=d></dialog><button id=b commandfor=t command=--Do-It>b</button>' +
    '<form id=f><button id=in commandfor=t command=--x>x</button></form><label id=l>a<input id=i></label><label id=m tabindex=0>b<input></label>';
flush();
const $ = (id) => document.getElementById(id), b = $('b'), t = $('t');
let heard = [];
for (const id of ['t', 'p', 'd']) $(id).addEventListener('command', (e) => heard.push([id, e.command, e.source, e instanceof CommandEvent && !e.bubbles && e.isTrusted]));

assert(b.command === '--Do-It' && b.commandForElement === t && b.type === 'button', 'the properties');
b.click();
assert(heard.length === 1 && heard[0][1] === '--Do-It' && heard[0][2] === b && heard[0][3], 'a custom command');
b.command = 'Show-MODAL'; assert(b.command === 'show-modal' && b.getAttribute('command') === 'Show-MODAL', 'a known one');
b.click(); b.command = 'nonsense'; assert(b.command === '', 'an unknown one'); b.click();
assert(heard.length === 1, 'neither is for a <div>');
$('in').click(); assert(heard.length === 1, 'in a form only a type=button does it');
$('in').type = 'button'; $('in').click(); assert(heard.length === 2, 'and that does');

b.commandForElement = $('d'); assert(b.getAttribute('commandfor') === '' && b.commandForElement === $('d'), 'set to an element');
b.command = 'show-modal'; b.click(); assert($('d').open && $('d').matches(':modal'), 'opens');
b.command = 'request-close'; b.value = 'v'; b.click(); assert(!$('d').open && $('d').returnValue === 'v', 'and closes: ' + $('d').returnValue);
assert(threw(() => { b.commandForElement = {}; }) === 'TypeError', 'an Element only');
b.commandForElement = null; assert(!b.hasAttribute('commandfor') && b.commandForElement === null, 'cleared');
b.popoverTargetElement = $('p'); b.click(); assert($('p').matches(':popover-open') && b.popoverTargetElement === $('p'), 'popoverTargetElement');
b.click(); assert(!$('p').matches(':popover-open'), 'closed again');

// A button in a shadow tree: the page sees its host.
const root = $('host').attachShadow({ mode: 'open' });
root.innerHTML = '<button command=show-popover></button><div></div>';
const inner = root.firstElementChild; inner.commandForElement = $('p');
let toggled = null; $('p').addEventListener('toggle', (e) => { toggled = e; }, { once: true });
heard = []; inner.click();
assert(heard.length === 1 && heard[0][2] === $('host') && $('p').matches(':popover-open'), 'source is the host');
assert(waitUntil(() => toggled) && toggled.source === $('host'), 'of the toggle too, after its dispatch');
inner.command = '--mine'; inner.commandForElement = $('host');
let own = null; $('host').addEventListener('command', (e) => { own = e; }); inner.click();
assert(own && own.target === $('host') && own.source === $('host'), 'its own host can be the target');
b.commandForElement = root.lastElementChild; assert(b.commandForElement === null, 'not into a shadow tree');

assert(new CommandEvent('x', { command: null }).command === 'null' && threw(() => new CommandEvent('x', { source: {} })) === 'TypeError' &&
    new ToggleEvent('x', { source: t }).source === t && threw(() => new FormDataEvent('formdata')) === 'TypeError', 'constructors');

$('l').focus(); assert(document.activeElement === $('i'), 'a label gives focus to its control');
$('m').focus(); assert(document.activeElement === $('m'), 'but for one with a tabindex');
console.log('button commands ok');
