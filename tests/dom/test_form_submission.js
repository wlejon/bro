// What a form does when it is submitted, and the members of the elements that
// belong to one.
const threw = (f) => { try { f(); return ''; } catch (e) { return e.name; } };
document.body.innerHTML = '<iframe name=out style="width:200px;height:100px"></iframe>' +
    '<form id=f action="hover_child?old=1#part" target=out><label id=l>Q <input name=q value="a b&amp;\u00e9"></label><input type=image id=im>' +
    '<fieldset id=s><legend id=g>x</legend><input type=checkbox name=c checked><output id=o>5</output></fieldset>' +
    '<button id=b name=go value=1>go</button></form><form id=other><button id=ob></button></form>' +
    '<dialog id=d><form method=dialog id=df><button id=db value=yes>y</button></form></dialog>';
flush();
const $ = (id) => document.getElementById(id), f = $('f'), frame = document.querySelector('iframe');

assert(f.elements === f.elements && f.length === 5 && f.elements.length === 5, 'the controls, but image buttons: ' + f.length);
assert($('s').type === 'fieldset' && $('s').elements.length === 2 && $('s').form === f && $('g').form === f, 'fieldset and legend');
assert($('l').control === f.elements.q && $('l').form === f, 'label');
$('o').value = '7';
assert($('o').type === 'output' && $('o').defaultValue === '5' && $('o').textContent === '7', 'output');
$('ob').type = 'nonsense'; assert($('ob').type === 'submit', 'button type');
$('ob').setAttribute('commandfor', 'd'); assert($('ob').type === 'button', 'a command button does not submit'); $('ob').removeAttribute('commandfor');

const v = f.elements.q.validity;
assert(v instanceof ValidityState && v === f.elements.q.validity && v.valid, 'one ValidityState');
f.elements.q.setCustomValidity('no\r\nway');
assert(v.customError && !v.valid && f.elements.q.validationMessage === 'no\nway', 'and current');
f.elements.q.setCustomValidity('');

assert(threw(() => f.requestSubmit($('l'))) === 'TypeError' && threw(() => f.requestSubmit($('ob'))) === 'NotFoundError', 'requestSubmit checks');

// Submitting again from the submit event does nothing.
let submits = 0;
f.addEventListener('submit', () => { ++submits; f.requestSubmit(); });
$('b').click();
assert(submits === 1, 'one submit event: ' + submits);
const search = () => frame.contentWindow?.location?.search;
assert(waitUntil(() => search() === '?q=a+b%26%C3%A9&c=on&go=1'), 'the action loads in its target with the entries: ' + search());
assert(frame.contentWindow.location.hash === '#part', 'and keeps its fragment');

$('d').showModal(); $('db').click();
assert(!$('d').open && $('d').returnValue === 'yes', 'method=dialog');
const loose = document.createElement('form'); let heard = 0;
loose.addEventListener('submit', () => ++heard); loose.requestSubmit();
assert(heard === 0, 'a form in no document is not submitted');
console.log('form submission ok');
