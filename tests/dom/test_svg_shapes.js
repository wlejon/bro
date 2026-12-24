// An <svg>'s shapes take the pointer, have lengths, and use symbols from
// elsewhere in the page.
const $ = (s) => document.querySelector(s), is = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);
document.body.innerHTML = `<style>body{margin:0;background:#fff} svg{display:block} #a:hover{fill:rgb(1,2,3)}</style>
<svg id=s width=200 height=100 viewBox="0 0 100 50"><rect id=a x=0 y=0 width=20 height=20 /><g id=g transform="translate(30 0)"><circle id=c cx=10 cy=10 r=10 /><circle id=n cx=10 cy=10 r=5 pointer-events=none /></g>
<path id=o d="M60 0h20v20h-20z" fill=none stroke=red stroke-width=2 /><rect id=u x=0 y=30 width=20 height=20 /><rect id=v x=10 y=30 width=20 height=20 /></svg>
<svg width=40 height=40 id=i color="rgb(0,128,0)"><use href="#star"/></svg><svg style="display:none"><symbol id=star viewBox="0 0 10 10"><path d="M0 0h10v10h-10z" fill=currentColor /></symbol></svg>`;
flush(); const on = (x, y) => document.elementFromPoint(x, y)?.id;
is([on(10, 10), on(80, 20), on(62, 2), on(140, 20), on(121, 20), on(30, 80), on(195, 50)], 'a,c,s,s,o,v,s', 'what is where');
const hits = []; $('#s').addEventListener('click', (e) => hits.push(e.target.id + e.eventPhase)); $('#a').addEventListener('click', (e) => hits.push('own' + e.currentTarget.id));
click(10, 10); click(80, 20); click(140, 20); is(hits, 'owna,a3,c3,s2', 'clicks bubble from the shape');
mouseMove(10, 10); flush(); is(getComputedStyle($('#a')).fill, 'rgb(1, 2, 3)', ':hover'); is([getPixel(10, 10).r, getPixel(10, 10).b], '1,3', 'and drawn');
is([$('#o').getTotalLength(), $('#a').getTotalLength()], '80,80', 'lengths'); const p = $('#o').getPointAtLength(30); is([p.x, p.y], '80,10', 'a point along');
assert(Math.abs($('#c').getTotalLength() - 2 * Math.PI * 10) < 0.05 && $('#c').isPointInFill(new DOMPoint(10, 10)) && !$('#c').isPointInFill({ x: 1, y: 1 }) && $('#o').isPointInStroke({ x: 60, y: 10 }), 'a circle');
const y = $('#i').getBoundingClientRect().y; is([getPixel(5, y + 5).g, getPixel(35, y + 35).g], '128,128', 'a symbol of another <svg> fills this one');
console.log('svg shapes ok');
