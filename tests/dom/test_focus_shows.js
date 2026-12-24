// Focus brings its element into view and, from the keyboard, rings it; and
// :open is what is.
const $ = (s) => document.querySelector(s);
document.body.innerHTML = `<style>*{box-sizing:border-box} body{margin:0;background:#fff} #s{height:80px;overflow:auto;width:200px} button{border:0;background:#fff;padding:0;width:60px;height:20px} details:open{color:rgb(1,2,3)}</style>
<div style="padding:20px"><button id=a>a</button> <button id=b>b</button></div><div id=s><button id=top>t</button><div style="height:300px"></div><button id=deep>d</button></div><details id=d><summary>s</summary>x</details>`;
flush();
$('#deep').focus({ preventScroll: true }); assert($('#s').scrollTop === 0, 'told to stay');
$('#a').focus(); $('#deep').focus(); assert($('#s').scrollTop > 200, 'shown: ' + $('#s').scrollTop);
const at = $('#s').scrollTop; $('#deep').focus(); $('#a').focus(); assert($('#s').scrollTop === at, 'and nothing else moves'); $('#top').focus(); assert($('#s').scrollTop <= 3 && $('#top').getBoundingClientRect().y >= $('#s').getBoundingClientRect().y, 'back up: ' + $('#s').scrollTop);
const ring = (e) => { const r = e.getBoundingClientRect(), p = getPixel(r.x + r.width / 2 | 0, r.y - 2 | 0); return p.b > 200 && p.r < 90; };
mouseDown($('#a').getBoundingClientRect().x + 4, 24); mouseUp($('#a').getBoundingClientRect().x + 4, 24); flush(); assert(document.activeElement === $('#a') && !ring($('#a')), 'none from the mouse');
keyDown('Tab'); keyUp('Tab'); flush(); assert(document.activeElement === $('#b') && ring($('#b')) && !ring($('#a')), 'a ring from the keyboard: ' + document.activeElement.id);
const c = () => getComputedStyle($('#d')).color; assert(c() !== 'rgb(1, 2, 3)', 'closed'); $('#d').open = true; flush(); assert(c() === 'rgb(1, 2, 3)', ':open ' + c()); $('#d').open = false; flush(); assert(c() !== 'rgb(1, 2, 3)', 'and closed again');
console.log('focus shows ok');
