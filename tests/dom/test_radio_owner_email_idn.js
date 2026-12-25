// Radios whose form owner changes by the form's id or by leaving the document,
// and email domains in other scripts.
const box = document.createElement('div'); document.body.append(box);
const fill = (html) => { box.innerHTML = html; const all = [...box.querySelectorAll('input')]; for (const r of all) r.checked = true; return all; };
const on = (radios) => radios.map((r) => +r.checked).join('');

let radios = fill('<form id="A"></form><form id="A"><input type=radio name=g></form><input type=radio name=g form=A><input type=radio name=g>');
assert(on(radios) === '111', 'three groups: ' + on(radios));
box.firstChild.id = 'other';
assert(radios[1].form === box.children[1] && on(radios) === '011', 'the id is another form\'s now: ' + on(radios));

radios = fill('<form id="out"></form><div><form id="in"><input type=radio name=g><input type=radio name=g form=out></form><input type=radio name=g></div>');
const [outside, inside] = box.querySelectorAll('form');
assert(radios[1].form === outside && on(radios) === '111', 'apart: ' + on(radios));
box.lastElementChild.remove();
assert(radios[1].form === inside && on(radios) === '011', 'out of the document it is its ancestor\'s: ' + on(radios));
box.remove();

const email = document.createElement('input'); email.type = 'email';
email.value = 'test@ex\u00e4mle.com'; assert(email.value === 'test@xn--exmle-hra.com' && email.validity.valid, email.value);
email.value = 'plain@example.com'; assert(email.value === 'plain@example.com', email.value);
email.multiple = true; email.value = 'a@ex\u00e4mle.com, user@\u304a.com';
assert(email.value === 'a@xn--exmle-hra.com,user@xn--t8j.com' && email.validity.valid, email.value);
