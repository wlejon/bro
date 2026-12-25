// Sizes that follow content: replaced elements under min and max, field-sizing,
// calc-size(), and transitions to and from `auto`, `display` and `overlay`.
const is = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);
const near = (got, want, what, by = 0.6) => assert(Math.abs(got - want) <= by, `${what}: ${got}, not ${want}`);
const $ = (id) => document.getElementById(id);
const show = (css, html) => { document.body.innerHTML = `<style>*{margin:0;padding:0} ${css}</style>${html}`; flush(); };

// The CSS 2.1 10.4 table: both limits hold, and so does the ratio.
const canvas = '<canvas width=1600 height=900 style="display:block;max-width:100%;max-height:100%"></canvas>';
for (const [name, css, html] of [
    ['a block', '#p{width:400px;height:200px}', `<div id=p>${canvas}</div>`],
    ['a flex container', '#p{width:400px;height:200px;display:flex}', `<div id=p>${canvas}</div>`],
    ['a grid', '#p{width:400px;height:200px;display:grid;grid-template:minmax(0,1fr)/minmax(0,1fr)}', `<div id=p>${canvas}</div>`],
    ['a grid in a grid', '#p,#q{display:grid;grid-template:minmax(0,1fr)/minmax(0,1fr)} #p{width:400px;height:200px}', `<div id=p><div id=q>${canvas}</div></div>`],
]) {
    show(css, html);
    const r = document.querySelector('canvas').getBoundingClientRect();
    near(r.width, 355.6, `width in ${name}`);
    near(r.height, 200, `height in ${name}`);
}

show('input,textarea,select{field-sizing:content;font:16px monospace;border:0} textarea{width:200px}',
    '<input id=i value=ab><input id=j placeholder=abcdef><textarea id=t>one</textarea><select id=s><option>a<option>a much longer one</select>');
const w = (id) => $(id).getBoundingClientRect().width, h = (id) => $(id).getBoundingClientRect().height;
const two = w('i'), line = h('t'), short = w('s');
assert(w('j') > two * 2, `the placeholder counts: ${w('j')} beside ${two}`);
$('i').value = 'abcdefgh'; flush();
near((w('i') - 1) / (two - 1), 4, 'an input is as wide as its text', 0.3);
$('t').value = 'one\ntwo\nthree'; flush();
near(h('t'), 3 * line, 'a textarea is as high as its lines', 1);
$('s').selectedIndex = 1; flush();
assert(w('s') > short * 3, `a select is as wide as what it shows: ${short}, then ${w('s')}`);

show('#p{width:300px} #a{width:calc-size(max-content, size + 20px);font:16px monospace} #m{width:max-content;font:16px monospace} #c{height:calc-size(auto, size / 2)} #c div{height:80px}',
    '<div id=p><div id=a>word</div><div id=m>word</div><div id=c><div></div></div></div>');
near(w('a'), w('m') + 20, 'calc-size() over max-content');
near(h('c'), 40, 'calc-size() over an automatic height');
for (const display of ['block', 'flex', 'inline-block', 'grid']) {
    show(`#x,#y,#z{display:${display}} #x{max-height:calc-size(auto, size / 4)} #y{min-height:calc-size(auto, size + 20px)} #z{height:calc-size(auto, size - 10px)} i{display:block;height:80px;width:9px}`,
        '<div id=x><i></i></div><div id=y><i></i></div><div id=z><i></i></div>');
    is([h('x'), h('y'), h('z')], '20,100,70', `calc-size() heights of ${display}`);
}

// Halfway between 0 and auto is half of what auto comes to.
const steps = 'transition:height 1s linear;';
show(`:root{interpolate-size:allow-keywords} #d{overflow:hidden;height:0;${steps}} #d.open{height:auto} #d div{height:100px}`, '<div id=d><div></div></div>');
advanceTime(16);
$('d').className = 'open'; flush(); advanceTime(500);
near(h('d'), 50, 'on its way to auto', 4);
advanceTime(600); near(h('d'), 100, 'there');
$('d').className = ''; flush(); advanceTime(500);
near(h('d'), 50, 'and back', 4);
advanceTime(600); near(h('d'), 0, 'closed');
show(`#d{overflow:hidden;height:0;${steps}} #d.open{height:auto} #d div{height:100px}`, '<div id=d><div></div></div>');
$('d').className = 'open'; flush();
near(h('d'), 100, 'at once without interpolate-size');

// A property a rule stops setting goes back over time too.
show('#o{width:100px;height:10px;transition:margin-left 1s linear} #o.on{margin-left:100px}', '<div id=o class=on></div>');
advanceTime(16); $('o').className = ''; flush(); advanceTime(500);
near($('o').getBoundingClientRect().x, 50, 'back to the initial value', 4);

// A popover stays shown, and on top, until its closing transitions are done.
show('#v{width:50px;height:50px;opacity:1;transition:opacity 1s linear,display 1s allow-discrete,overlay 1s allow-discrete} #v:not(:popover-open){opacity:0}', '<div id=v popover>x</div>');
$('v').showPopover(); flush();
is(getComputedStyle($('v')).overlay, 'auto', 'overlay, open');
advanceTime(16); $('v').hidePopover(); flush(); advanceTime(400);
is([getComputedStyle($('v')).display, getComputedStyle($('v')).overlay], 'block,auto', 'closing');
assert(+getComputedStyle($('v')).opacity < 0.8, 'fading: ' + getComputedStyle($('v')).opacity);
advanceTime(800); flush();
is([getComputedStyle($('v')).display, getComputedStyle($('v')).overlay], 'none,none', 'closed');
console.log('content sizes ok');
