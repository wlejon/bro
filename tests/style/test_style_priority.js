// element.style and !important: set, read apart from the value, and applied.

const eq = (got, want, what) => assert(got === want, `${what}: ${JSON.stringify(got)}, not ${JSON.stringify(want)}`);
const style = document.createElement('style');
style.textContent = '#imp { color: rgb(1, 2, 3) !important; }';
document.head.appendChild(style);
const el = document.createElement('div');
el.id = 'imp';
document.body.appendChild(el);

el.style.setProperty('color', 'red');
eq(getComputedStyle(el).color, 'rgb(1, 2, 3)', 'a normal one loses to the sheet');
el.style.setProperty('color', 'red', 'IMPORTANT');
eq(getComputedStyle(el).color, 'rgb(255, 0, 0)', 'an important one wins');
eq(el.style.color, 'red', 'the value alone');
eq(el.style.getPropertyValue('color'), 'red', 'getPropertyValue');
eq(el.style.getPropertyPriority('color'), 'important', 'getPropertyPriority');
eq(el.style.cssText, 'color: red !important;', 'cssText');
el.style.setProperty('color', 'blue', 'urgent');
eq(el.style.color, 'red', 'another priority sets nothing');
el.style.color = 'blue !important';
eq(el.style.color, 'red', 'nor does a value with one in it');
el.style.color = 'blue';
eq(el.style.getPropertyPriority('color'), '', 'a plain write takes the priority away');
el.style.cssText = 'width: 5px !important';
eq(el.style.getPropertyPriority('width'), 'important', 'from cssText');
eq(el.style.removeProperty('width'), '5px', 'what removeProperty answers');

el.remove();
style.remove();
