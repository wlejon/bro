// Form-associated custom elements: what they hear of forms and fieldsets that
// change elsewhere, upgrades, reset, focus, and :valid out of the document.
const calls = [];
class Field extends HTMLElement {
    static formAssociated = true;
    constructor() { super(); this.i = this.attachInternals(); }
    formAssociatedCallback(form) { calls.push(form ? form.className : 'none'); }
    formDisabledCallback(on) { calls.push(on); }
    formResetCallback() { calls.push('reset'); }
}
customElements.define('x-face', Field);
const $ = (s) => document.querySelector(s);
const heard = () => calls.splice(0).join();

document.body.innerHTML = '<form class=a></form><x-face form=t></x-face><form class=b></form>';
const x = $('x-face'), a = $('.a'), b = $('.b');
assert(heard() === '' && x.i.form === null, 'no form of that id yet');
a.id = 't'; assert(heard() === 'a', 'an id given');
b.id = 't'; assert(heard() === '', 'the first still');
a.remove(); assert(heard() === 'b' && x.i.form === b, 'the first one removed');
document.body.prepend(a); assert(heard() === 'a', 'and back');
a.removeAttribute('id'); b.remove(); assert(heard() === 'b,none' && x.i.form === null, 'none left');

document.body.innerHTML = '<fieldset disabled><legend><x-face></x-face></legend></fieldset>';
const set = $('fieldset'), y = $('x-face'), first = document.createElement('legend');
assert(heard() === '' && y.matches(':enabled') && set.elements.length === 1, 'the first legend is spared');
set.prepend(first); assert(heard() === 'true' && y.matches(':disabled'), 'no longer the first');
first.remove(); assert(heard() === 'false', 'the first again');

// Upgraded in place: a control only once constructed, and restyled then.
document.head.insertAdjacentHTML('beforeend', '<style>x-late { color: rgb(0, 0, 0) } x-late:valid { color: rgb(0, 128, 0) }</style>');
document.body.innerHTML = '<fieldset><x-late></x-late></fieldset>';
const late = $('x-late'), colour = () => { flush(); return getComputedStyle(late).color; };
assert(colour() === 'rgb(0, 0, 0)', 'not yet valid');
let during = -1;
customElements.define('x-late', class extends HTMLElement {
    static formAssociated = true;
    constructor() { super(); during = $('fieldset').elements.length; }
});
assert(during === 0 && $('fieldset').elements.length === 1 && colour() === 'rgb(0, 128, 0)', 'upgraded: ' + during + colour());

document.body.innerHTML = '<form class=r><x-face></x-face><button type=reset></button></form>';
heard();
$('.r').reset(); assert(heard() === 'reset', 'reset() tells it before it returns');
$('button').click(); assert(heard() === '', 'a press does not');
Promise.resolve().then(() => calls.push('after'));
assert(waitUntil(() => calls.length === 2) && heard() === 'reset,after', 'but in a microtask');

const z = $('x-face');
z.focus(); assert(document.activeElement !== z, 'no tabindex, no focus');
z.tabIndex = 0; z.setAttribute('disabled', ''); z.focus(); assert(document.activeElement !== z, 'nor disabled');
z.removeAttribute('disabled'); z.focus(); assert(document.activeElement === z, 'focused');
z.i.setValidity({ badInput: true }, 'one\r\ntwo\rthree', z);
assert(z.i.validationMessage === 'one\ntwo\nthree', 'newlines, and itself as the anchor');

// Out of the document.
const out = document.createElement('fieldset');
out.innerHTML = '<input required>';
assert(out.matches(':invalid') && out.firstChild.matches(':invalid'), 'invalid');
out.firstChild.value = 'v'; assert(out.matches(':valid') && !out.matches(':invalid'), 'valid');
console.log('form-associated ok');
