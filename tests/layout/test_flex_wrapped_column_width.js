// A wrapping column that its contents size is as wide as its lines side by side,
// where it has a height to break them at. Chromium's numbers.
const box = (style, inner = '') => `<div style="box-sizing:content-box;${style}">${inner}</div>`;
const items = box('width:20px;height:30px') + box('width:15px;height:30px') + box('width:10px;height:10px');
const width = (style, want, inner = items) => {
    document.body.innerHTML = box(`display:inline-flex;flex-direction:column;flex-wrap:wrap;${style}`, inner);
    const got = document.body.firstElementChild.getBoundingClientRect().width;
    assert(Math.abs(got - want) < 0.1, `${style}: ${got}, not ${want}`);
    return document.body.firstElementChild;
};
width('height:50px', 35);
width('max-height:50px', 35);
width('min-height:50px', 20);
width('', 20);
width('height:50px;gap:5px 7px', 42);
width('height:50px;width:min-content', 20);
width('height:50px;padding:3px;border:1px solid', 43);
width('height:50px', 45, box('width:20px;flex:1 1 60px') + box('width:25px;flex:0 1 10px') + box('width:7px;flex:0 0 40px;margin:0 2px'));

// It follows a height, an item and a sibling that change after layout.
const el = width('height:50px', 35);
const now = (want, what) => {
    const got = el.getBoundingClientRect().width;
    assert(got === want, `${what}: ${got}, not ${want}`);
};
el.style.height = '100px';
now(20, 'room for all in one line');
el.style.height = '30px';
now(45, 'a line each');
el.children[1].style.width = '30px';
now(60, 'a wider item');
el.children[2].remove();
now(50, 'one less');

// Whoever holds it takes its width, and what stands in it is where it was.
document.body.innerHTML = box('display:flex;width:300px', box('display:flex;flex-direction:column;flex-wrap:wrap;height:50px', items) + box('width:10px;height:10px'));
const [column, after] = document.body.firstElementChild.children;
const left = (e) => e.getBoundingClientRect().left - column.getBoundingClientRect().left;
assert(left(after) === 35, `what follows it: ${left(after)}`);
assert(left(column.children[1]) === 20 && left(column.children[2]) === 20, 'its second line');
console.log('wrapped column width ok');
