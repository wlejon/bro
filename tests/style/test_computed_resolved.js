// getComputedStyle: used insets, computed lengths without a box, automatic
// minimum sizes, pseudo-elements, enumeration, and that it cannot be written.

const eq = (got, want, what) => assert(got === want, `${what}: ${JSON.stringify(got)}, not ${JSON.stringify(want)}`);
const threw = (fn) => { try { fn(); } catch (e) { return e.name; } return ''; };

const style = document.createElement('style');
style.textContent = `
  #cb { position: relative; width: 400px; height: 200px; }
  #scroller { overflow: hidden; width: 300px; height: 100px; }
  #t { width: 40px; height: 20px; }
  #t::before { content: "x"; }
  #t::highlight(mark) { color: rgb(0, 128, 0); }
  #none { display: none; font-size: 20px; }
  #none::before { content: "Foo"; }
  #flex { display: flex; }
`;
document.head.appendChild(style);
const root = document.createElement('div');
root.innerHTML = '<div id="cb"><div id="scroller"><div id="t"></div></div></div><div id="none"></div>' +
    '<div id="flex"><div id="item"></div></div><span id="inline"></span>';
document.body.appendChild(root);
const id = (name) => document.getElementById(name);
const t = id('t');
const cs = getComputedStyle(t);
const insets = () => [cs.top, cs.right, cs.bottom, cs.left].join(' ');

// Insets.
t.style.cssText = 'position: absolute; top: 10%; left: calc(25% - 2px)';
eq(insets(), '20px 262px 160px 98px', 'absolute: percentages and auto as used');
t.style.cssText = 'position: relative; top: 1em; right: 10%; font-size: 10px';
eq(insets(), '10px 30px -10px -30px', 'relative: auto is the other side turned round');
t.style.cssText = 'position: sticky; top: 50%';
eq(insets(), '50px auto auto auto', 'sticky: of the scrollport, auto kept');
t.style.cssText = 'top: 10%; left: 2em; font-size: 10px';
eq(insets(), '10% auto auto 20px', 'static: the computed value');
t.style.cssText = '';

// Without a box, the computed value with its lengths in px.
const none = id('none'), ncs = getComputedStyle(none);
for (const [value, want] of [['calc(100% - 1em)', 'calc(100% - 20px)'], ['min(20em, 100%)', 'min(400px, 100%)'],
    ['calc(2em + 8px)', '48px'], ['50%', '50%']]) {
    none.style.width = value;
    eq(ncs.width, want, value);
}
id('inline').style.width = '10%';
eq(getComputedStyle(id('inline')).width, '10%', 'an inline box');

// Automatic minimum sizes.
eq(cs.minWidth, '0px', 'a block');
eq(getComputedStyle(id('item')).minWidth, 'auto', 'a flex item');
eq(ncs.minWidth, '0px', 'no box');

// Flow-relative names.
t.style.marginLeft = '7px';
eq(cs.marginInlineStart, '7px', 'margin-inline-start');
eq(cs.blockSize, '20px', 'block-size');

// Pseudo-elements.
eq(getComputedStyle(none, '::before').content, '"Foo"', 'of an element that is not shown');
eq(getComputedStyle(id('flex'), '::before').display, 'block', 'an item, were there one');
eq(getComputedStyle(t, '::highlight( mark').color, 'rgb(0, 128, 0)', 'with an argument');
eq(getComputedStyle(t, 'before').width, '40px', 'no colon: the element');
for (const bad of ['::nothing', ':marker', '::before ', '::before,::after', '::highlight()'])
    eq(getComputedStyle(t, bad).length, 0, bad);

// Enumeration.
t.style.setProperty('--mine', '1');
const names = [...cs];
eq(names.length, cs.length, 'as many as its length');
assert(names.includes('block-size') && names.includes('width') && names.includes('--mine'), 'longhands and custom ones');
assert(!names.includes('margin') && !names.includes('padding-block'), 'no shorthands');
eq(cs.item(3), cs[3], 'item() and an index');

// A new object each time, and read-only.
assert(getComputedStyle(t) !== getComputedStyle(t), 'a new object');
for (const [what, write] of [['a property', () => { cs.color = 'red'; }], ['an alias', () => { cs.webkitTransition = 'none'; }],
    ['cssText', () => { cs.cssText = ''; }], ['setProperty', () => cs.setProperty('color', 'red')],
    ['removeProperty', () => cs.removeProperty('color')]])
    eq(threw(write), 'NoModificationAllowedError', what);

root.remove();
eq(cs.color, '', 'in no document');
eq(cs.length, 0, 'and nothing in it');
style.remove();
