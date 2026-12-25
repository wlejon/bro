// attachInternals: a form-associated custom element (host_element_internals.cpp).
const threw = (f) => { try { f(); return ''; } catch (e) { return e.name; } };
const calls = [];
customElements.define('x-field', class extends HTMLElement {
    static formAssociated = true;
    constructor() { super(); this.i = this.attachInternals(); }
    formAssociatedCallback(form) { calls.push('form:' + (form ? form.id : null)); }
    formDisabledCallback(disabled) { calls.push('disabled:' + disabled); }
    formResetCallback() { calls.push('reset'); }
});
customElements.define('x-plain', class extends HTMLElement { constructor() { super(); this.i = this.attachInternals(); } });

document.head.insertAdjacentHTML('beforeend', '<style>x-field:invalid { color: rgb(255, 0, 0) } x-field:valid { color: rgb(0, 128, 0) } x-field:state(open) { width: 77px; display: block }</style>');
document.body.innerHTML = '<form id=f><label id=l for=x>Name</label><fieldset id=s><x-field id=x name=n></x-field></fieldset></form>';
flush();
const f = document.getElementById('f'), x = document.getElementById('x'), i = x.i;
assert(calls[0] === 'form:f' && i.form === f, 'associated: ' + calls);
assert(i.labels.length === 1 && i.labels[0].id === 'l', 'its label');
assert([...f.elements].includes(x), 'listed in form.elements');
assert(threw(() => x.attachInternals()) === 'NotSupportedError', 'attached once');
assert(threw(() => document.createElement('div').attachInternals()) === 'NotSupportedError', 'custom elements only');
assert(threw(() => document.createElement('x-plain').i.setFormValue('1')) === 'NotSupportedError', 'form-associated only');

i.setFormValue('hello');
assert(new FormData(f).get('n') === 'hello', 'submits its value');
const several = new FormData(); several.append('a', '1'); several.append('b', new File(['z'], 'z.txt'));
i.setFormValue(several);
assert(new FormData(f).get('a') === '1' && new FormData(f).get('b').name === 'z.txt' && !new FormData(f).has('n'), 'or its entries');
i.setFormValue(null);
assert([...new FormData(f)].length === 0, 'or nothing');

const colour = () => { flush(); return getComputedStyle(x).color; };
assert(i.willValidate && i.checkValidity() && colour() === 'rgb(0, 128, 0)', 'valid at first');
assert(threw(() => i.setValidity({ valueMissing: true })) === 'TypeError', 'a message is needed');
i.setValidity({ valueMissing: true }, 'Fill it in');
let invalid = 0; x.addEventListener('invalid', () => invalid++);
assert(!i.checkValidity() && invalid === 1 && i.validity.valueMissing && i.validationMessage === 'Fill it in', 'invalid');
assert(!f.checkValidity() && f.matches(':invalid') && colour() === 'rgb(255, 0, 0)', 'and so is the form');
i.setValidity({});
assert(f.checkValidity() && colour() === 'rgb(0, 128, 0)', 'valid again');

i.states.add('open');
assert(x.matches(':state(open)') && !x.matches(':state(shut)'), ':state()');
flush(); assert(getComputedStyle(x).width === '77px', 'styled by it');
i.states.delete('open');
assert(!x.matches(':state(open)') && i.states.size === 0, 'and no longer');

calls.length = 0;
document.getElementById('s').disabled = true; flush();
assert(calls.join() === 'disabled:true' && x.matches(':disabled') && !i.willValidate, 'disabled: ' + calls);
document.getElementById('s').disabled = false; f.reset(); flush();
assert(calls.join() === 'disabled:true,disabled:false,reset', 'reset: ' + calls);
i.role = 'switch'; i.ariaLabel = 'Dark';
assert(i.role === 'switch' && i.ariaLabel === 'Dark' && !x.hasAttribute('role'), 'ARIA without attributes');
console.log('element internals ok');
