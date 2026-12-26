// ::details-content: the box round what a <details> shows besides its summary.

const eq = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);
const sheet = document.createElement('style');
sheet.textContent = `
  details { width: 200px; }
  details > summary { display: block; height: 20px; }
  details::details-content { padding: 5px; background: rgb(0, 0, 255); color: rgb(1, 2, 3); }
  details.slow::details-content { padding: 0; height: 0;
    transition: height 1s linear, content-visibility 1s linear allow-discrete; }
  details.slow[open]::details-content { height: 100px; }`;
document.head.appendChild(sheet);
const d = document.createElement('details');
d.innerHTML = '<summary>s</summary><p id="p" style="margin: 0; height: 30px"></p><div id="q" style="height: 10px"></div>';
document.body.prepend(d);
const height = () => d.getBoundingClientRect().height;
const part = (name) => getComputedStyle(d, '::details-content').getPropertyValue(name);
const p = d.querySelector('#p');

eq(height(), 20, 'closed: the summary alone');
eq(part('content-visibility'), 'hidden', 'closed');
eq(p.checkVisibility(), false, 'closed content is not shown');

d.open = true;
eq(height(), 70, 'open: 30 and 10 in a padding of 5');
eq(part('content-visibility'), 'visible', 'open');
eq(part('display'), 'block', 'a block');
eq(getComputedStyle(p).color, 'rgb(1, 2, 3)', 'what is in it inherits from it');
eq(getComputedStyle(p).width, '190px', 'and is laid out in it');
eq(p.checkVisibility(), true, 'shown');
p.style.height = '50px';
eq(height(), 90, 'a child grows');
d.insertAdjacentHTML('beforeend', '<div style="height: 7px"></div>');
eq(height(), 97, 'and one comes');
flush();
const r = d.getBoundingClientRect();
eq(Array.from(getPixels(r.x + 2, r.y + 22, 1, 1).data).slice(0, 3), '0,0,255', 'its background in the padding');

// Script sees none of it.
eq(d.shadowRoot, null, 'shadowRoot');
eq(p.parentNode === d && p.assignedSlot === null, true, 'the tree');
eq(d.children.length, 4, 'children');
eq(d.innerHTML.includes('slot'), false, 'innerHTML');
let path = null;
d.addEventListener('ping', (e) => { path = e.composedPath(); });
p.dispatchEvent(new Event('ping', { bubbles: true }));
eq(path[0] === p && path[1] === d, true, 'composedPath');

// Closing: it stays shown until its height has gone.
d.open = false;
eq(height(), 20, 'closed again');
d.className = 'slow';
d.open = true;
flush();
advanceTime(1100);
eq(height(), 120, 'opened');
d.open = false;
flush();
advanceTime(500);
assert(height() > 21 && height() < 119, `half closed: ${height()}`);
eq(part('content-visibility'), 'visible', 'shown on the way');
advanceTime(700);
eq(height(), 20, 'gone');
eq(part('content-visibility'), 'hidden', 'hidden at the end');

d.remove();
sheet.remove();

// A flex or grid one has it with no rule for it: the content is one item, which
// takes no room while closed, and is in nobody's way in an audit.
for (const display of ['flex', 'grid']) {
  const f = document.createElement('details');
  f.style.cssText = `display: ${display}; flex-direction: column; width: 200px`;
  f.innerHTML = '<summary style="height: 20px">s</summary><div style="display: flex; height: 30px">one line of it</div><button style="display: block; height: 40px; width: 90px">two</button>';
  const below = document.createElement('button');
  below.style.cssText = 'display: block; width: 90px; height: 40px';
  below.textContent = 'below';
  document.body.prepend(f, below);
  eq(f.getBoundingClientRect().height, 20, `${display}, closed`);
  flush();
  eq(bro.eye.audit().issues.filter((i) => i.kind === 'overlap').length, 0, `${display}: nothing overlaps`);
  f.open = true;
  eq(f.getBoundingClientRect().height, 90, `${display}, open`);
  f.open = false;
  eq(f.getBoundingClientRect().height, 20, `${display}, closed again`);
  f.remove();
  below.remove();
}
