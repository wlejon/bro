// <selectedcontent>: the copy of the selected option, and when it is made.
const made = [];
customElements.define('sc-part', class extends HTMLElement {
  constructor() { super(); made.push('new'); }
  connectedCallback() { made.push('in'); }
  disconnectedCallback() { made.push('out'); }
});
const host = document.createElement('div'); document.body.append(host);
const build = (attrs, options) => {
  host.innerHTML = `<select ${attrs}><button><selectedcontent></selectedcontent></button>${options}</select>`;
  const select = host.firstChild;
  return [select, select.querySelector('selectedcontent')];
};
// How many changes since it was last asked, those already delivered too.
const watch = (el) => {
  let told = 0;
  const seen = new MutationObserver((records) => { told += records.length; });
  seen.observe(el, { childList: true });
  return () => { const n = told + seen.takeRecords().length; told = 0; return n; };
};

let [select, sc] = build('', '<option><b>one</b><script></' + 'script><iframe></iframe></option><option id=two>two</option><option disabled>three</option>');
assert(sc instanceof HTMLSelectedContentElement && sc.innerHTML === '<b>one</b>', 'filled by the markup, without scripts and frames: ' + sc.innerHTML);
assert(sc.firstChild !== select.options[0].firstChild, 'a copy');
let changes = watch(sc);
select.selectedIndex = 1; assert(sc.innerHTML === 'two' && changes() === 1, 'selectedIndex, in one change');
select.selectedIndex = 1; assert(changes() === 0, 'nothing for the same option');
select.options[0].selected = true; assert(sc.innerHTML === '<b>one</b>', 'selected');
select.value = 'two'; assert(sc.innerHTML === 'two', 'value');
select.selectedIndex = -1; assert(sc.innerHTML === '' && select.selectedIndex === -1, 'none selected: ' + sc.innerHTML);
changes(); select.append(new Option('four')); assert(select.selectedIndex === 0 && sc.textContent === 'one' && changes() === 1, 'an insertion selects the first');
select.append(new Option('five')); assert(changes() === 0, 'an option nobody selected changes nothing');
select.append(new Option('six', 'six', true, true), new Option('seven')); assert(sc.innerHTML === 'six' && changes() === 1, 'one inserted selected');

// Removals follow in a microtask, once.
select.options[select.selectedIndex].remove();
assert(sc.innerHTML === 'six', 'not at once');
let later = false; Promise.resolve().then(() => { later = true; });
assert(waitUntil(() => later) && sc.innerHTML === '<b>one</b>' && changes() === 1, 'but after: ' + sc.innerHTML);

// Attributes.
[select, sc] = build('multiple', '<option>a</option><option selected>b</option>');
assert(sc.innerHTML === '', 'not with multiple'); select.multiple = false; assert(sc.innerHTML === 'b', 'until it is gone');
[select, sc] = build('size=2', '<option disabled>a</option>');
select.size = 1; assert(sc.innerHTML === '', 'all disabled'); select.options[0].disabled = false; assert(sc.innerHTML === 'a', 'enabled');

// More of them, nested ones, and moving.
const second = document.createElement('selectedcontent'), nested = document.createElement('selectedcontent');
nested.textContent = 'mine'; second.append(nested); select.firstChild.append(second);
assert(second.innerHTML === 'a' && nested.textContent === 'mine' && !nested.parentNode, 'one put in later');
const other = document.createElement('select'); other.innerHTML = '<button></button><option>z</option>'; host.append(other);
other.firstChild.moveBefore(second, null); assert(second.innerHTML === 'a', 'moved: not at once');
assert(waitUntil(() => second.innerHTML === 'z'), 'and then its new select\'s');

// Custom elements in it have run when the call returns.
[select] = build('', '<option>a</option><option><sc-part></sc-part></option>');
made.length = 0; select.selectedIndex = 1; assert(made.join() === 'new,in', made.join());
select.selectedIndex = 0; assert(made.join() === 'new,in,out', made.join());

// A form's reset.
const form = document.createElement('form'); host.append(form); form.append(select);
select.options[1].defaultSelected = true; select.selectedIndex = 0; form.reset();
assert(select.selectedIndex === 1 && select.querySelector('selectedcontent sc-part'), 'reset');
host.remove();
