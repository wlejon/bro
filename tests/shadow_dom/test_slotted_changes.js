// A slotted child's changes reach the shadow elements round its slot: they are
// laid out and painted again with it.

const host = document.createElement('div');
host.style.cssText = 'position: absolute; left: 0; top: 0; width: 100px';
host.innerHTML = '<div id="kid" style="height: 20px; background: rgb(255, 0, 0)"></div>';
document.body.appendChild(host);
const root = host.attachShadow({ mode: 'open' });
root.innerHTML = '<div id="outer"><div id="inner"><slot></slot></div></div>';
const kid = host.firstElementChild;
const height = (id) => root.getElementById(id).getBoundingClientRect().height;
const eq = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);

flush();
eq(height('inner'), 20, 'round the child');
kid.style.height = '50px';
eq(height('inner'), 50, 'a taller child');
eq(height('outer'), 50, 'and what is round that');
kid.innerHTML = '<div style="height: 70px"></div>';
kid.style.height = 'auto';
eq(height('inner'), 70, 'content of its own');
kid.firstElementChild.style.height = '30px';
eq(height('outer'), 30, 'a change below the child');

// Text of the host's own, shown in the slot.
const text = host.appendChild(document.createTextNode('one'));
const oneLine = height('inner');
assert(oneLine > 30, `text adds a line: ${oneLine}`);
text.data = 'one two three four five six seven eight nine ten';
assert(height('inner') > oneLine, `longer text wraps: ${height('inner')}`);
text.remove();

const pixel = () => Array.from(getPixels(50, 10, 1, 1).data).slice(0, 3).join(',');
flush();
eq(pixel(), '255,0,0', 'painted');
kid.style.background = 'rgb(0, 128, 0)';
flush();
eq(pixel(), '0,128,0', 'painted again');

host.remove();
