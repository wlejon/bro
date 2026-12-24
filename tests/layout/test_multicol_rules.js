// Columns: a count and a width together, the gap they have by default, and
// rules that stop at a heading spanning them.
const is = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);
const at = (x, y) => { const p = getPixel(x, y); return [p.r, p.g, p.b].join(); };
const show = (css, html) => { document.body.innerHTML = `<style>*{margin:0;padding:0;box-sizing:border-box} body{background:#fff} #m{width:420px;font-size:20px;${css}} i{display:block;height:40px} h2{column-span:all;height:30px}</style><div id=m>${html}</div>`; flush(); };
const xs = () => [...new Set([...document.querySelectorAll('i')].map((e) => e.getBoundingClientRect().x))].join();
const four = '<i></i><i></i><i></i><i></i>';
show('column-count:2', four); is(xs(), '0,220', 'a normal gap is 1em');
show('columns:4 200px', four); is(xs(), '0,220', 'as many as fit');
show('columns:2 50px', four); is(xs(), '0,220', 'and no more than the count');
show('column-width:200px;column-gap:0', four); is(xs(), '0,210', 'by width alone');
show('column-count:2;column-rule:2px solid rgb(255,0,0)', '<i></i><i></i><h2></h2><i></i><i></i>');
is(document.querySelector('h2').getBoundingClientRect().y, 40, 'the heading');
is([at(210, 20), at(210, 55), at(210, 90), at(200, 20)].join(' '), '255,0,0 255,255,255 255,0,0 255,255,255', 'rules beside the columns only');
console.log('multicol rules ok');
