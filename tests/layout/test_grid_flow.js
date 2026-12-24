// grid-auto-flow: column and dense; a form's controls of one name; a drag selects no text.
const grid = (css, html) => { document.body.innerHTML = `<style>body{margin:0} #g{display:grid;width:600px;${css}} #g>*{height:20px}</style><div id=g>${html}</div>`; flush();
    return [...document.querySelectorAll('#g>*')].map((e) => { const r = e.getBoundingClientRect(); return [r.x, r.y, r.width].map(Math.round).join(); }).join(' '); };
const is = (css, want, html = '<i></i>'.repeat(3)) => { const got = grid(css, html); assert(got === want, `${css}: ${got}, not ${want}`); };
is('grid-auto-flow:column', '0,0,200 200,0,200 400,0,200');
is('grid-auto-flow:column;grid-auto-columns:minmax(100px,1fr);gap:15px', '0,0,190 205,0,190 410,0,190');
is('grid-auto-flow:column;grid-auto-columns:250px', '0,0,250 250,0,250 500,0,250');
is('grid-auto-flow:column;grid-auto-columns:50px 80px', '0,0,50 50,0,80 130,0,50');
is('grid-auto-flow:column;grid-template-rows:20px 20px;grid-auto-columns:60px', '0,0,60 0,20,60 60,0,60 60,20,60 120,0,60', '<i></i>'.repeat(5));
is('grid-auto-flow:column;grid-auto-columns:60px;grid-auto-rows:20px', '60,20,60 0,0,60 0,20,60 60,0,60', '<b style="grid-area:2/2"></b>' + '<i></i>'.repeat(3));
is('grid-template-columns:repeat(3,100px);grid-auto-rows:20px', '0,0,200 0,20,200 200,20,100', '<b style="grid-column:span 2"></b><b style="grid-column:span 2"></b><i></i>');
is('grid-template-columns:repeat(3,100px);grid-auto-rows:20px;grid-auto-flow:dense', '0,0,200 0,20,200 200,0,100', '<b style="grid-column:span 2"></b><b style="grid-column:span 2"></b><i></i>');

document.body.innerHTML = '<form><input name=one><input type=checkbox name=tag value=a><input type=checkbox name=tag value=b checked><input type=radio name=r value=x checked><input type=radio name=r value=y></form>';
const { elements } = document.querySelector('form');
assert(elements.one.tagName === 'INPUT', 'one of a name is the control');
assert(elements.tag instanceof RadioNodeList && elements.tag instanceof NodeList && elements.tag.length === 2, 'several are a list');
assert([...elements.tag].map((b) => b.checked).join() === 'false,true', 'which iterates');
assert(elements.r.value === 'x', 'its value is the picked radio\'s'); elements.r.value = 'y';
assert(elements.r[1].checked && !elements.r[0].checked && elements.r.value === 'y', 'and picks it');

document.body.innerHTML = '<div id=a draggable=true style="width:200px;height:40px">drag this text</div><p id=b style="height:40px">over that text</p>'; flush();
let started = 0; document.getElementById('a').addEventListener('dragstart', () => started++);
const y = document.getElementById('b').getBoundingClientRect().y + 10;
mouseMove(20, 20); mouseDown(20, 20); for (let i = 1; i <= 4; i++) mouseMove(20 + 10 * i, 20 + (y - 20) * i / 4); mouseUp(60, y);
assert(started === 1 && getSelection().toString() === '', 'dragged ' + started + ', selected "' + getSelection() + '"');
document.getElementById('a').draggable = false; mouseMove(20, 20); mouseDown(20, 20); mouseMove(40, 20); mouseMove(90, 20); mouseUp(90, 20);
assert(getSelection().toString().length > 2, 'text not draggable is selected');
console.log('grid flow ok');
