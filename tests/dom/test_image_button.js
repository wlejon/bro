// <input type=image>: its picture's load, its size, how it is drawn, and its press.
const svg = (w, h, colour) => `data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='${w}' height='${h}'><rect width='${w}' height='${h}' fill='${colour}'/></svg>`;
const make = (attrs, parent = document.body) => {
    const el = document.createElement('input');
    el.heard = [];
    for (const type of ['load', 'error']) el.addEventListener(type, () => el.heard.push(type));
    for (const [name, value] of Object.entries(attrs)) el.setAttribute(name, value);
    if (parent) parent.append(el);
    return el;
};
const size = (el) => `${el.width}x${el.height}`;
document.head.insertAdjacentHTML('beforeend', '<style>input { margin: 0 }</style>');

const a = make({ type: 'image', src: svg(40, 20, 'red') });
assert(waitUntil(() => a.heard.length) && a.heard.join() === 'load', 'its picture loads: ' + a.heard);
assert(size(a) === '40x20' && a.offsetWidth === 40 && a.offsetHeight === 20, 'of its own size, no border: ' + size(a));
a.setAttribute('width', '10'); assert(size(a) === '10x5', 'one side given: ' + size(a));
a.height = 30; assert(size(a) === '10x30' && a.getAttribute('height') === '30', 'both: ' + size(a));
a.style.width = '16px'; assert(size(a) === '16x30', 'CSS decides: ' + size(a));
a.style.display = 'none'; assert(size(a) === '10x30', 'not rendered, the attributes: ' + size(a));
for (const [text, want] of [['10px', 10], ['1.9', 1], ['-0.5', 0], ['-10', 40], ['abc', 40], ['', 40]]) {
    a.setAttribute('width', text); assert(Object.is(a.width, want), `width="${text}": ${a.width}`);
}
a.type = 'text'; assert(size(a) === '0x0', 'none of a text field');

const loose = make({ type: 'image', src: svg(12, 8, 'blue') }, null);
assert(waitUntil(() => loose.heard.length) && size(loose) === '12x8', 'loaded out of the document: ' + size(loose));
const broken = make({ type: 'image', src: 'no_such_picture.png', alt: 'Send' });
assert(waitUntil(() => broken.heard.length) && broken.heard.join() === 'error', 'a missing one: ' + broken.heard);
assert(broken.offsetWidth > 10 && broken.offsetHeight > 5, 'shows its alt: ' + broken.offsetWidth);

// A type given last starts the load; another src loads that.
const late = make({ src: svg(5, 5, 'red') });
flush(); assert(late.heard.length === 0, 'a text field loads nothing');
late.type = 'image'; assert(waitUntil(() => late.heard.length === 1), 'now it does');
late.src = svg(6, 7, 'red'); assert(waitUntil(() => late.heard.length === 2) && size(late) === '6x7', 'the next: ' + size(late));

document.body.innerHTML = '<form><input name=t><input type=image alt=Go></form>';
const form = document.querySelector('form');
let submitter = null;
form.addEventListener('submit', (e) => { e.preventDefault(); submitter = e.submitter; });
form.lastElementChild.click();
assert(submitter === form.lastElementChild, 'a press submits');
console.log('image button ok');
