// What an app's frame is laid out with: grid-template with areas, a pane that
// scrolls in a grid of the window's height, justify-content: end, a flex
// fieldset's legend, individual transforms under the pointer.
const S = (css, html) => { document.body.innerHTML = `<style>body{margin:0} *{box-sizing:border-box} ${css}</style>${html}`; flush(); };
const box = (id) => { const r = document.getElementById(id).getBoundingClientRect(); return [r.x, r.y, r.width, r.height].map((v) => Math.round(v)).join(); };
const is = (id, want, what) => assert(box(id) === want, `${what}: ${box(id)}, not ${want}`);
const tall = '<div style="height:3000px"></div>';

S('#s{display:grid;height:500px;grid-template-rows:40px minmax(0,1fr) 20px} main{display:grid;grid-template-columns:1fr 200px;min-height:0} #a{overflow:auto}',
  `<div id=s><header></header><main id=m><section id=c></section><aside id=a>${tall}</aside></main><footer id=f></footer></div>`);
is('m', `0,40,${innerWidth},440`, 'the middle'); is('a', `${innerWidth - 200},40,200,440`, 'the pane'); is('c', `0,40,${innerWidth - 200},440`, 'beside it');
assert(document.getElementById('a').scrollHeight === 3000, 'which scrolls');
document.getElementById('s').style.height = '300px'; flush(); is('a', `${innerWidth - 200},40,200,240`, 'made smaller');
document.getElementById('s').style.height = '700px'; flush(); is('a', `${innerWidth - 200},40,200,640`, 'and larger');

S('#g{display:grid;width:300px;gap:0 10px;grid-template:"t n o" 20px "t b b" / 50px 1fr auto} #t{grid-area:t} #n{grid-area:n} #b{grid-area:b;height:30px}',
  '<div id=g><div id=t></div><div id=n></div><div id=b></div></div>');
is('t', '0,0,50,50', 'an area over two rows'); is('n', '60,0,230,20', 'one'); is('b', '60,20,240,30', 'over two columns');

S('#m{display:flex;width:300px} #m>*{width:50px;height:10px}', '<div id=m><div id=x></div></div>');
for (const [css, x] of [['justify-content:end', 250], ['justify-content:right', 250], ['justify-content:end;flex-direction:row-reverse', 250], ['justify-content:start;flex-direction:row-reverse', 0], ['justify-content:end;direction:rtl', 0], ['align-items:end;height:40px', 0]]) {
    const m = document.getElementById('m'); m.style.cssText = css; flush();
    const r = document.getElementById('x').getBoundingClientRect();
    assert(r.x === x && r.y === (css.startsWith('align') ? 30 : 0), `${css}: ${r.x},${r.y}`);
}
for (const d of ['grid', 'flex', 'block']) { S(`#p{display:${d};position:absolute;height:fit-content} #q{height:33px;width:20px}`, '<div id=p><div id=q></div></div>'); is('p', '0,0,20,33', d + ' fit-content'); }

S('fieldset{display:flex;margin:0;border:2px solid;padding:10px;width:200px} legend{height:20px;padding:0} i{height:30px;width:40px}', '<fieldset id=fs><legend id=l>L</legend><i id=i1></i><i id=i2></i></fieldset>');
assert(document.getElementById('l').getBoundingClientRect().y === 0, 'the legend in the border');
is('i1', '12,30,40,30', 'the items under it'); is('i2', '52,30,40,30', 'side by side');

S('#t{position:absolute;left:0;top:0;width:20px;height:20px;translate:calc(50px + 50px) calc(20px * 2);rotate:0deg;scale:2}', '<div id=t></div>');
is('t', '90,30,40,40', 'translate and scale');
assert(document.elementFromPoint(125, 65)?.id === 't' && document.elementFromPoint(5, 5)?.id !== 't', 'the pointer finds it there');
console.log('app shell ok');
