// Every length unit where a length is taken, the sizes a query container gives,
// letter case, and what @container and @supports ask.

const eq = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);
const near = (got, want, what) => assert(Math.abs(parseFloat(got) - want) < 0.1, `${what}: ${got}, not ${want}`);
const box = document.createElement('div');
box.innerHTML = '<div id="c"><div id="t"><span id="s">x</span></div></div>';
document.body.appendChild(box);
const t = box.querySelector('#t');
const sheet = document.createElement('style');
document.head.appendChild(sheet);
const base = '#c { width: 400px; height: 200px; font-size: 20px; line-height: 30px; } ';
const css = (text, prop, pseudo) => {
  sheet.textContent = base + text;
  t.getBoundingClientRect();
  return getComputedStyle(t, pseudo)[prop];
};

// Lines and fonts.
eq(css('#t { width: 2lh; }', 'width'), '60px', 'lh');
eq(css('#t { font-size: 1lh; }', 'fontSize'), '30px', 'font-size: 1lh is of the parent\'s line');
eq(css('#t { line-height: 2lh; }', 'lineHeight'), '60px', 'line-height: 2lh too');
eq(css('html { line-height: 25px; } #t { width: 3rlh; }', 'width'), '75px', 'rlh');
const cap = parseFloat(css('#t { width: 10cap; }', 'width'));
assert(cap > 100 && cap < 200, `cap: ${cap}`);
eq(css('#t { width: calc(1lh + 10px); }', 'width'), '40px', 'in a calculation');

// The container's.
const size = '#c { container-type: size; } ', inline = '#c { container-type: inline-size; } ';
eq(css(size + '#t { width: 50cqw; }', 'width'), '200px', 'cqw');
eq(css(size + '#t { height: 50cqh; }', 'height'), '100px', 'cqh');
eq(css(size + '#t { width: 10cqi; }', 'width'), '40px', 'cqi');
eq(css(size + '#t { width: 10cqb; }', 'width'), '20px', 'cqb');
eq(css(size + '#t { width: 10cqmin; }', 'width'), '20px', 'cqmin');
eq(css(size + '#t { width: 10cqmax; }', 'width'), '40px', 'cqmax');
eq(css(inline + '#t { font-size: 10cqi; width: 2em; }', 'fontSize'), '40px', 'font-size in cqi');
eq(getComputedStyle(t).width, '80px', 'em of it');
eq(css(inline + '#t { padding-left: min(5cqw, 30px); }', 'paddingLeft'), '20px', 'in min()');
near(css(inline + '#t { height: 10cqh; }', 'height'), innerHeight / 10, 'an axis no container has is the viewport\'s');
near(css('#t { width: 10cqw; }', 'width'), innerWidth / 10, 'no container at all');
eq(css(size + '#c { writing-mode: vertical-lr; } #t { width: 10cqi; }', 'width'), '20px', 'cqi down the page');
eq(css('#t { container-type: inline-size; width: 300px; } #t::before { content: "x"; display: block; width: 10cqw; }', 'width', '::before'),
   '30px', 'a pseudo-element\'s container is its element');
css(size + '#t { width: 50cqw; }', 'width');
box.querySelector('#c').style.width = '300px';
eq(getComputedStyle(t).width, '150px', 'followed when the container is resized');
box.querySelector('#c').style.width = '';

// Letter case.
eq(css('#t { WIDTH: 50PX; Color: RED; DISPLAY: Inline-Block; }', 'width'), '50px', 'a name and a unit in capitals');
eq(getComputedStyle(t).color, 'rgb(255, 0, 0)', 'a colour');
eq(getComputedStyle(t).display, 'inline-block', 'a keyword');

// @container.
const asks = (query, setup = size) => css(`${setup} #t { height: 1px; } @container ${query} { #t { height: 2px; } }`, 'height') === '2px';
for (const q of ['(width >= 20em)', '(width = 400px)', '(min-width: calc(10em + 200px))', '(width > 10vw)', '(300px < width <= 400px)',
                 '(aspect-ratio: 2)', '(aspect-ratio > 3 / 2)', '(aspect-ratio: calc(4 / 2))', '(inline-size > 300px)', '(width: 25rem)'])
  assert(asks(q), `@container ${q} holds`);
for (const q of ['(width > 20em)', '(width > 50%)', '(width > 1foo)', '(min-width: calc(10em + 201px))', 'not (width >= 20em)', '(width: calc(400))'])
  assert(!asks(q), `@container ${q} does not`);
assert(asks('(width >= 20rem)', 'html { font-size: 20px; } ' + size), 'rem is of the root');
assert(!asks('(width >= 21rem)', 'html { font-size: 20px; } ' + size), 'and not 16px');
assert(asks('(inline-size: 200px)', size + '#c { writing-mode: vertical-lr; }'), 'inline-size down the page');
const styles = '#c { --a: 5px; --n: 3; --empty: ; }';
for (const q of ['style(--a)', 'style(--a: 5px)', 'style(--empty)', 'style(--none: initial)', 'style(--a > 4px)', 'style(1 < --n <= 3)',
                 'style(not (--none))', 'style((--a: 5px) and (--n: 3))'])
  assert(asks(q, styles), `@container ${q} holds`);
for (const q of ['style(--none)', 'style(--a: initial)', 'style(--a > 5px)', 'style(--n > 1px)', 'style(--none > 1)'])
  assert(!asks(q, styles), `@container ${q} does not`);

// @supports.
for (const c of ['(display: grid)', '(width: 1cqw)', '((display: grid) and (color: red)) or (color: nope)', 'not (color: nope)', '(--x: anything)',
                 '(content: ")")', '(color: red !important)', '(selector(:hover))', 'font-format(woff2)', '(border: 1px solid red)'])
  assert(CSS.supports(c), `supports ${c}`);
for (const c of ['(width: 1foo)', '(display: grid) and (color: red) or (color: blue)', '(display: grid) junk', 'not(color: nope)',
                 '(border: 1px foo)', '(border-radius: 1px / )', '(outline: red blue)', 'font-tech(nothing)', '(display)'])
  assert(!CSS.supports(c), `does not support ${c}`);

// The math functions and angles in a colour.
eq(css('#t { color: rgb(round(up, 100.2, 1) pow(10, 2) sqrt(400)); }', 'color'), 'rgb(101, 100, 20)', 'math in rgb()');
eq(css('@keyframes k { FROM { width: 10px; } TO { width: 10px; } } #t { animation: k 100s; }', 'width'), '10px', 'FROM and TO');

sheet.remove();
box.remove();
