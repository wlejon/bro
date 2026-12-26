// A table's background and border go around its rows, not its captions.
document.body.innerHTML = `<style>*{box-sizing:content-box}body{margin:0;background:#fff}
table{margin:10px;border-spacing:0;border:4px solid rgb(0,0,255);background:rgb(0,200,0)}
caption{height:20px}caption+caption{caption-side:bottom}td{padding:0;width:60px;height:30px}</style>
<table><caption></caption><caption></caption><tr><td></td></tr></table>`;
flush();
const at = (x, y) => { const p = getPixel(x, y); return [p.r, p.g, p.b].join(); };
const box = document.querySelector('table').getBoundingClientRect();
assert([box.x, box.y, box.width, box.height].join() === '10,10,68,78', 'its box has the captions: ' + JSON.stringify(box));
// down the middle: above, the caption, the border, the row, the border, the caption below
const got = [5, 20, 32, 50, 66, 80].map((y) => at(40, y)).join(' ');
const want = '255,255,255 255,255,255 0,0,255 0,200,0 0,0,255 255,255,255';
assert(got === want, `${got}, not ${want}`);
console.log('table caption paint ok');
