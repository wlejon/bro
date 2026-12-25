// Custom properties: cycles, the CSS-wide keywords and the roll-backs, empty
// and invalid values, and var() put in as tokens of its own.

const eq = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);
const box = document.createElement('div');
box.innerHTML = '<div id="t"></div>';
document.body.appendChild(box);
const t = box.querySelector('#t');
const sheet = document.createElement('style');
document.head.appendChild(sheet);
const custom = (name) => getComputedStyle(t).getPropertyValue(name).trim();
const css = (text, prop) => {
  sheet.textContent = text;
  return prop.startsWith('--') ? custom(prop) : getComputedStyle(t)[prop];
};

// Cycles: every property in one is invalid, what only leads to one is not.
eq(css('#t { --a: var(--a); --b: 1px; }', '--a'), '', 'itself');
eq(css('#t { --a: var(--a, 3px); }', '--a'), '', 'itself, with a fallback');
const loop = '#t { --a: var(--b); --b: var(--c); --c: var(--a); --d: var(--a, 7px); }';
eq(css(loop, '--a'), '', 'a cycle of three');
eq(custom('--c'), '', 'its last');
eq(custom('--d'), '7px', 'one that leads to it takes its fallback');
eq(css('#t { --a: var(--b, var(--a)); --b: 5px; }', '--a'), '5px', 'a fallback not taken makes no cycle');
eq(css('div { --a: 4px; } #t { --a: var(--a); }', '--a'), '', 'nor does the parent\'s value stand in');

// The keywords.
const parent = '#t { } div:has(> #t) { --p: 9px; } ';
eq(css(parent + '#t { --p: inherit; }', '--p'), '9px', 'inherit');
eq(css(parent + '#t { --p: unset; }', '--p'), '9px', 'unset');
eq(css(parent + '#t { --p: initial; }', '--p'), '', 'initial');
eq(css(parent + '#t { --p: initial; width: var(--p, 6px); }', 'width'), '6px', 'initial takes the fallback');
eq(css(parent + '#t { --p: var(--none, INHERIT); }', '--p'), '9px', 'a keyword from a fallback');
eq(css(parent + '#t { --p: 1px; } #t { --p: revert; }', '--p'), '9px', 'revert');
eq(css('@layer a, b; @layer a { #t { --p: 1px; } } @layer b { #t { --p: 2px; } #t { --p: revert-layer; } }', '--p'), '1px', 'revert-layer');
eq(css('div { --p: 1px; } #t { --p: 2px; --p: revert-rule; }', '--p'), '1px', 'revert-rule');

// And for ordinary properties.
eq(css('@layer a, b; @layer a { #t { width: 11px; } } @layer b { #t { width: 12px; } #t { width: revert-layer; } }', 'width'), '11px', 'width: revert-layer');
eq(css('div { height: 13px; } #t { height: 14px; height: revert-rule; }', 'height'), '13px', 'height: revert-rule');
eq(css('div { height: 13px; } #t { height: var(--none, revert-rule); }', 'height'), '13px', 'from a fallback');
eq(css('div { color: rgb(1, 2, 3); } #t { color: rgb(4, 5, 6); } #t { color: revert; }', 'color'), 'rgb(1, 2, 3)', 'color: revert inherits');

// Empty is a value, the fallback is not taken for it.
eq(css('#t { --e: ; width: calc(5px var(--e, + 5px)); }', 'width'), '5px', 'an empty value');
eq(css('#t { --e:; --f: var(--e, 1px); width: var(--f, 8px); }', '--f'), '', 'handed on');

// Tokens do not run together, braces hold a whole fallback.
eq(css('#t { --a: 5; width: 3px; width: var(--a)px; }', 'width') !== '5px', true, 'no gluing');
eq(css('#t { --a: 2px; --b: 3px; margin: var(--a)var(--b); }', 'marginLeft'), '3px', 'two values');
eq(css('#t { width: var(--none, {15px}); }', 'width'), '15px', 'a fallback in braces');

// A malformed var() makes the declaration none at all.
for (const bad of ['var()', 'var(, 10px)', 'var({})', 'var(--x {--y})', 'var(--x, 1px {2px})', 'var(x)'])
  eq(css(`#t { width: 16px; width: ${bad}; }`, 'width'), '16px', bad);

// A registered one: a value not of its syntax acts as `unset`.
const typed = '@property --n { syntax: "<length>"; inherits: false; initial-value: 21px; } ';
eq(css(typed + '#t { --n: red; }', '--n'), '21px', 'not a length');
eq(css(typed + '#t { --n: var(--n); }', '--n'), '21px', 'a cycle');

sheet.remove();
box.remove();
