// bro.eye.style: which declaration gives a value, and why each other lost.
document.body.innerHTML = `
<style id=sheet>
  @layer base { #a { color: gray } }
  .x { color: red; margin: 1px 2px; font-size: 20px }
  div.x { color: green }
  div.x { color: blue; width: 30 }
  #a { --gap: 7px; padding: var(--gap) }
</style>
<div id=a class=x><span id=kid>text</span></div><svg id=v><rect id=r fill="red"></rect></svg>`;
flush();
const of = (id, p) => bro.eye.style(document.getElementById(id), p);

const c = of('a', 'color');
assert(c.from === 'declared' && c.computed === 'rgb(0, 0, 255)' && c.element.id === 'a', JSON.stringify(c));
assert(c.winner.selector === 'div.x' && c.winner.value === 'blue' && c.winner.specificity.join() === '0,1,1' && c.winner.origin === 'page', JSON.stringify(c.winner));
assert(c.winner.file === '<style#sheet>' && c.winner.line === 5, `its place: ${c.winner.file}:${c.winner.line}`);
assert(c.beaten.map((d) => `${d.value} ${d.lost}`).join() === 'green order,red specificity,gray layer', JSON.stringify(c.beaten));
assert(c.beaten[2].layer === 'base');

// a shorthand's part, a name as a script writes it, and what a variable gives
const m = of('a', 'marginLeft');
assert(m.property === 'margin-left' && m.winner.property === 'margin' && m.winner.gives === '2px', JSON.stringify(m));
assert(of('a', 'padding-top').winner.gives === '7px');
assert(of('a', '--gap').winner.value === '7px' && of('kid', '--gap').from === 'inherited');

// inherited: the element it comes from
const k = of('kid', 'fontSize');
assert(k.from === 'inherited' && k.element.id === 'a' && k.winner.value === '20px' && k.computed === '20px', JSON.stringify(k));

// nothing says anything of it; a value it cannot take
assert(of('a', 'opacity').from === 'initial' && of('a', 'opacity').winner === null);
const w = of('a', 'width');
assert(w.from === 'initial' && w.beaten.length === 1 && w.beaten[0].lost === 'invalid' && w.beaten[0].value === '30', JSON.stringify(w));

// the style attribute, and what beats it
const a = document.getElementById('a');
a.style.color = 'pink';
assert(of('a', 'color').winner.origin === 'style attribute' && of('a', 'color').beaten[0].lost === 'inline');
document.getElementById('sheet').textContent += ' .x { color: teal !important }';
const i = of('a', 'color');
assert(i.winner.value === 'teal' && i.beaten[0].value === 'pink' && i.beaten[0].lost === 'importance', JSON.stringify(i));
assert(of('r', 'fill').winner.origin === 'attribute');

// bro's own sheet has no file
assert(of('a', 'display').winner.origin === 'bro' && of('a', 'display').winner.file === null);

// what cannot be asked says so
const says = (f, words) => { try { f(); } catch (e) { assert(e.message.includes(words), e.message); return; } assert(false, 'did not throw: ' + words); };
says(() => of('a', 'margin'), 'margin-top');
says(() => of('a', 'colour'), "is it 'color'?");
says(() => bro.eye.style(document.createElement('p'), 'color'), 'in no document');

// a value the property cannot take leaves an element's own style as it was
a.style.width = '40px';
a.style.width = '50';
assert(a.style.width === '40px', a.style.width);
