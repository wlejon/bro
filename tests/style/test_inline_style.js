// Test element.style (inline style) getters and setters

const root = document.getElementById('root');
const el = document.createElement('div');
root.appendChild(el);

// Set via style property
el.style.width = '100px';
assert(el.style.width === '100px', 'style.width getter');

el.style.backgroundColor = 'red';
assert(el.style.backgroundColor === 'red', 'style.backgroundColor getter');

// style.cssText
el.style.cssText = 'height: 50px; color: blue;';
assert(el.style.height === '50px', 'cssText sets height');
assert(el.style.color === 'blue', 'cssText sets color');

// setAttribute('style', ...) should work
el.setAttribute('style', 'width: 200px; margin: 10px;');
assert(el.style.width === '200px', 'setAttribute style sets width');
assert(el.style.margin === '10px', 'setAttribute style sets margin');

// CSSOM: setting a property to the empty string REMOVES it (so the cascade can
// fall back to an author stylesheet) — it must not linger as `display: ;`.
el.setAttribute('style', 'display: none; width: 10px;');
assert(el.style.display === 'none', 'inline display set');
el.style.display = '';
assert(el.style.display === '', 'display getter empty after clear');
assert(el.style.cssText.indexOf('display') === -1, 'display removed from cssText: ' + el.style.cssText);
assert(el.style.width === '10px', 'sibling property survives the clear');
// setProperty(name, '') is the same as the property setter '' — also removes
el.style.setProperty('width', '');
assert(el.style.width === '', 'setProperty empty removes width');
assert(el.style.cssText.indexOf('width') === -1, 'width removed from cssText: ' + el.style.cssText);
// a whitespace-only value counts as empty too
el.style.color = 'red';
el.style.color = '   ';
assert(el.style.color === '', 'whitespace-only value removes the property');

// Shorthands and their longhands answer for each other.
const eq = (got, want, what) => assert(got === want, `${what}: '${got}', not '${want}'`);
const s = el.style;
s.cssText = '';
s.margin = '5px';
eq(s.marginLeft, '5px', 'a side of a margin');
s.marginTop = '1px';
eq(s.margin, '1px 5px 5px', 'a margin with a side set after it');
s.margin = '5px';
eq(s.marginTop, '5px', 'a margin set again is over the side');
eq(getComputedStyle(el).marginTop, '5px', 'and applies');
s.marginTop = '';
eq(s.marginTop, '', 'a side taken out');
eq(s.marginLeft, '5px', 'leaves the others');
eq(s.margin, '', 'and no whole margin');
s.margin = '';
eq(s.cssText, '', 'margin takes out every side');
s.border = '1px solid red';
s.borderLeftWidth = '3px';
eq(s.borderTopStyle, 'solid', 'a part of a border');
eq(s.borderWidth, '1px 1px 1px 3px', 'its widths');
s.border = '1px solid red';
eq(s.borderLeftWidth, '1px', 'the same border set again');
s.cssText = 'overflow-x: hidden; overflow-y: scroll; background: red;';
eq(s.overflow, 'hidden scroll', 'overflow of its two');
eq(s.backgroundColor, 'red', 'the colour of a background');

// The declarations of a style attribute.
el.setAttribute('style', 'color: red; /* margin: 1px; */ width: 7px; /* x */ height: 8px');
eq(s.width, '7px', 'after a comment');
eq(s.height, '8px', 'with a comment before its name');
eq(s.margin, '', 'nothing of what is in one');
el.setAttribute('style', 'width: 7px !important; width: 9px; margin-top: 2px !important; margin: 4px');
eq(s.width, '7px', '!important stands');
eq(s.marginTop, '2px', 'also under a shorthand');
eq(s.marginLeft, '4px', 'which sets the rest');

// Cleanup
root.innerHTML = '';
