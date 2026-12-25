// ::scroll-button(), ::scroll-marker-group, ::scroll-marker and
// scroll-target-group.

const eq = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);
const sheet = document.createElement('style');
sheet.textContent = `
  body { margin: 0; }
  #s { width: 200px; height: 100px; overflow: auto; scrollbar-width: none; scroll-marker-group: after; }
  #s::scroll-marker-group { display: flex; height: 20px; width: 200px; }
  #s > div { height: 100px; }
  #s > div::scroll-marker { content: ""; width: 20px; height: 20px; background: rgb(255, 0, 0); }
  #s > div::scroll-marker:target-current { background: rgb(0, 128, 0); }
  #s.buttons::scroll-button(down) { content: "v"; display: block; box-sizing: border-box; width: 30px; height: 30px; }
  #s.buttons::scroll-button(down):disabled { opacity: 0.5; }
  #toc { scroll-target-group: auto; }
  #toc a { color: rgb(1, 1, 1); }
  #toc a:target-current { color: rgb(2, 2, 2); }`;
document.head.appendChild(sheet);
const root = document.createElement('div');
root.innerHTML = `<div id="s"><div id="i1"></div><div id="i2"></div><div id="i3"></div></div><div id="end" style="height: 10px"></div>
  <nav id="toc"><a href="#i1">1</a><a href="#i2">2</a><a href="#i3">3</a></nav>`;
document.body.prepend(root);
const s = root.querySelector('#s');
const items = Array.from(s.children);
const end = () => root.querySelector('#end').getBoundingClientRect().top - s.getBoundingClientRect().top;
const marker = (i) => getComputedStyle(items[i], '::scroll-marker').backgroundColor;
const link = (i) => getComputedStyle(root.querySelectorAll('#toc a')[i]).color;
const GREEN = 'rgb(0, 128, 0)', RED = 'rgb(255, 0, 0)';

eq(end(), 120, 'the group lies after the scroller');
eq(s.offsetHeight, 100, 'not in it');
eq([0, 1, 2].map(marker).join(' '), [GREEN, RED, RED].join(' '), 'the first is current');
eq([0, 1, 2].map(link).join(' '), 'rgb(2, 2, 2) rgb(1, 1, 1) rgb(1, 1, 1)', 'and the first link');
eq(s.children.length, 3, 'script sees no box');
eq(s.shadowRoot, null, 'nor their tree');

s.scrollTop = 100;
eq([0, 1, 2].map(marker).join(' '), [RED, GREEN, RED].join(' '), 'scrolled to the second');
eq(link(1), 'rgb(2, 2, 2)', 'and its link');
flush();
const at = s.getBoundingClientRect();
eq(Array.from(getPixels(at.x + 30, at.y + 110, 1, 1).data).slice(0, 3), '0,128,0', 'drawn');

// A click on a marker scrolls to its element, which is what is clicked.
let target = null;
s.addEventListener('click', (e) => { target = e.target; });
const click = (x, y) => {
  mouseMove(x, y);
  mouseDown(x, y);
  mouseUp(x, y);
  flush();
};
click(at.x + 50, at.y + 110);
eq(s.scrollTop, 200, 'the third');
eq(target && target.id, 'i3', 'its element is the target');
eq(marker(2), GREEN, 'current');

// The marker has the focus: an arrow goes to the next one, round the end.
const key = (name) => { keyDown(name); keyUp(name); flush(); };
key('ArrowRight');
eq(s.scrollTop, 0, 'round to the first');
key('ArrowRight');
eq(s.scrollTop, 100, 'and on');
s.scrollTop = 200;

// A counter in the text: wider for the one that counts to 111.
const counts = document.createElement('style');
counts.textContent = `
  #s { counter-reset: n 109; }
  #s > div { counter-increment: n; }
  #s::scroll-marker-group { display: block; width: fit-content; height: auto; font: 20px monospace; }
  #s > div::scroll-marker { content: counter(n); display: block; width: auto; }
  #s.one > div::scroll-marker { content: "110"; }`;
document.head.appendChild(counts);
const width = () => getComputedStyle(s, '::scroll-marker-group').width;
const counted = width();
s.className = 'one';
eq(counted, width(), 'three digits');
assert(parseFloat(counted) > 20, `counted: ${counted}`);
counts.remove();

// Buttons.
s.className = 'buttons';
eq(end(), 150, 'a button after the scroller');
eq(getComputedStyle(s, '::scroll-button(down)').opacity, '0.5', 'disabled at the end');
s.scrollTop = 0;
eq(getComputedStyle(s, '::scroll-button(down)').opacity, '1', 'enabled at the start');
flush();
click(at.x + 10, at.y + 110);
assert(s.scrollTop >= 50 && s.scrollTop <= 100, `most of a page: ${s.scrollTop}`);
eq(target, s, 'the scroller is the target');

items[1].remove();
s.className = '';
s.style.setProperty('scroll-marker-group', 'before');
eq(s.getBoundingClientRect().top - root.getBoundingClientRect().top, 20, 'the group before the scroller');
s.style.setProperty('scroll-marker-group', 'none');
eq(end(), 100, 'no boxes');

root.remove();
sheet.remove();
