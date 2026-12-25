// Calculations as the CSSOM writes them back, and the ones no property takes.

const el = document.createElement('div');
document.body.appendChild(el);
const set = (prop, value) => {
  el.removeAttribute('style');
  el.style.setProperty(prop, value);
  return el.style.getPropertyValue(prop);
};
const eq = (prop, value, want) => {
  const got = set(prop, value);
  assert(got === want, `${prop}: ${value} is "${got}", not "${want}"`);
};

for (const [value, want] of [
  ['calc(2px + 3px)', 'calc(5px)'],
  ['calc(50px + calc(40%))', 'calc(40% + 50px)'],
  ['calc(1in + 4px)', 'calc(100px)'],
  ['calc(calc(2 * calc(calc(3)) + 4) * 10px)', 'calc(100px)'],
  ['calc(1px + 1em - 2px)', 'calc(1em - 1px)'],
  ['calc(0px - clamp(1px, 1em, 1vh))', 'calc(0px - clamp(1px, 1em, 1vh))'],
  ['clamp(none, 2px, 3em)', 'min(2px, 3em)'],
  ['clamp(10px, 35px, 30px)', 'calc(30px)'],
  ['min(1%, 2%)', 'min(1%, 2%)'],
  ['max((min(10%, 30px) + 10px) * 2 + 10px, 5em + 5%)', 'max(10px + (2 * (10px + min(10%, 30px))), 5% + 5em)'],
  ['calc(1px * NaN)', 'calc(NaN * 1px)'],
  ['calc(1px * infinity)', 'calc(infinity * 1px)'],
  ['calc(100px * (10px / 2px))', 'calc(500px)'],
  ['calc(1px /* one */ + 2px)', 'calc(3px)'],
]) eq('width', value, want);
eq('opacity', 'round(1.1, 1)', 'calc(1)');
eq('transform', 'rotate(acos(1))', 'rotate(calc(0deg))');
eq('width', 'calc(var(--x) + 1px)', 'calc(var(--x) + 1px)');
eq('background-image', "url('a.png')", 'url("a.png")');

for (const value of ['calc([])', 'calc(7px * up)', 'min(1px, 0)', 'calc(1px+2px)', 'clamp(1px, 1px)', 'round(nearest, 1px)',
                     'calc(1px * 1px)', 'calc(1)', 'hypot(1, 2)', 'calc(1deg)'])
  eq('width', value, '');
eq('transform', 'rotate(asin())', '');
eq('opacity', 'hypot(1px)', '');
eq('transition-duration', 'calc(1px)', '');
eq('color', 'rgb(clamp(10, none, 20) 0 0)', '');

// And what is written back is laid out.
set('width', 'calc(50px + 2 * 25px)');
assert(el.offsetWidth === 100, `offsetWidth ${el.offsetWidth}`);
el.remove();
