// <select> with `appearance: base-select`: its parts, its list by mouse and by keyboard, and as a list box.
document.body.innerHTML = `<style>
    body { margin: 0 } select { margin: 10px; width: 160px }
    select, ::picker(select) { appearance: base-select }
    #own::picker(select) { appearance: auto }
    #s::picker(select) { background-color: rgb(1, 2, 3); opacity: 1; transition: opacity 1s }
    #s::picker(select)::before { content: 'Top'; display: block; height: 7px }
    @starting-style { #s::picker(select) { opacity: 0 } }
    select::picker-icon { color: rgb(4, 5, 6) }
    option { height: 30px }
</style><select id=s><button><b id=b>Pick</b></button><option>One</option><option disabled>Two</option><option>Three</option></select>
<select id=own><option>A</option><option>Bee</option><option>Beta</option></select>
<select id=many multiple size=3><option>A</option><option>B</option><option>C</option></select>
<p id=out style="margin-top: 300px">out</p>`;
flush();
const s = document.getElementById('s'), [one, two, three] = s.options, heard = [];
for (const type of ['input', 'change']) document.body.addEventListener(type, () => heard.push(type));
const part = (name, prop) => getComputedStyle(s, name)[prop];
const middle = (el) => { const r = el.getBoundingClientRect(); return [r.x + r.width / 2, r.y + r.height / 2]; };
const press = (el) => { click(...middle(el)); flush(); };
const key = (name) => { keyDown(name); keyUp(name); flush(); };
const shown = (el) => el.getBoundingClientRect().height > 0;

assert(s.shadowRoot === null && s.children.length === 4, 'its own parts are not the page\'s');
assert(s.offsetWidth === 160 && shown(document.getElementById('b')), 'its button is laid out');
assert(part('::picker(select)', 'backgroundColor') === 'rgb(1, 2, 3)' && part('::picker-icon', 'color') === 'rgb(4, 5, 6)', 'styled parts');
assert(!s.matches(':open') && !shown(one), 'closed');

press(s);
assert(s.matches(':open') && one.getBoundingClientRect().height === 30, 'a press opens it');
assert(Number(part('::picker(select)', 'opacity')) < 0.5, 'from its starting style: ' + part('::picker(select)', 'opacity'));
const gap = one.getBoundingClientRect().top - s.getBoundingClientRect().bottom;
assert(gap >= 7 && gap < 12, 'below the select, after its ::before: ' + gap);
press(two); assert(s.matches(':open') && s.selectedIndex === 0, 'a disabled option is not chosen');
press(three);
assert(!s.matches(':open') && s.selectedIndex === 2 && heard.join() === 'input,change', 'one is: ' + heard);
assert(document.activeElement === s, 'the select has the focus');
press(s); press(s); assert(!s.matches(':open'), 'a second press closes it');
press(s); press(document.getElementById('out')); assert(!s.matches(':open'), 'and one elsewhere');

s.focus(); heard.length = 0;
key('ArrowDown'); assert(s.matches(':open') && document.activeElement === three, 'a key opens it at the selected option');
key('ArrowUp'); assert(document.activeElement === one, 'past the disabled one');
key('t'); assert(document.activeElement === three, 'a letter finds one');
key('Escape'); assert(!s.matches(':open') && s.selectedIndex === 2 && document.activeElement === s, 'Escape leaves it');
key('Enter'); key('Home'); key('Enter');
assert(!s.matches(':open') && s.selectedIndex === 0 && heard.join() === 'input,change', 'Enter chooses: ' + heard);

const own = document.getElementById('own');
press(own); assert(!own.matches(':open') && !shown(own.options[0]), 'without a base picker, the list others have');
key('Escape'); own.focus(); heard.length = 0;
key('b'); assert(own.selectedIndex === 1, 'typed closed: ' + own.selectedIndex);
key('b'); assert(own.selectedIndex === 2, 'the next: ' + own.selectedIndex);
assert(heard.length === 4, 'each a change: ' + heard);

const many = document.getElementById('many'), chosen = () => [...many.selectedOptions].map((o) => o.text).join('');
assert(shown(many.options[0]) && Math.abs(many.offsetHeight - 74) <= 1, 'a list box is three rows high: ' + many.offsetHeight);
press(many.options[0]); press(many.options[1]); assert(chosen() === 'AB', 'a press selects: ' + chosen());
press(many.options[0]); assert(chosen() === 'B', 'or deselects: ' + chosen());
key('End'); key(' '); assert(chosen() === 'BC', 'so does Space: ' + chosen());

s.style.appearance = 'none'; flush();
assert(!shown(document.getElementById('b')), 'a control again');
console.log('base select ok');
