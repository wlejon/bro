// scroll-snap-stop, scroll-padding and margin, the snap events and what they
// name, scroll-state(snapped), and overscroll-behavior with nested scrollers.
const is = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);
const $ = (id) => document.getElementById(id);
const frames = (n) => { for (let i = 0; i < n; i++) advanceTime(16); };
document.body.innerHTML = `<style>*{margin:0} .s{width:200px;height:100px;overflow:auto} .p{height:100px}
#a{scroll-snap-type:y mandatory} #a .p{scroll-snap-align:start} #pad{scroll-snap-type:y mandatory;scroll-padding-top:10px} #pad .p{height:50px;scroll-snap-align:start;scroll-margin-top:5px}
#q .p{container-type:scroll-state} #q{scroll-snap-type:y mandatory} #q .p{scroll-snap-align:start} #q b{display:block;width:10px} @container scroll-state(snapped: y){#q b{width:20px}}
#in{overscroll-behavior:contain}</style>
<div id=a class=s>${[0, 1, 2, 3, 4, 5].map((i) => `<div class=p id=a${i}>x</div>`).join('')}</div>
<div id=pad class=s>${'<div class=p>x</div>'.repeat(10)}</div>
<div id=q class=s>${[0, 1, 2].map((i) => `<div class=p><b id=q${i}>x</b></div>`).join('')}</div>
<div id=out class=s><div id=in class=s><div style="height:150px">x</div></div><div style="height:900px"></div></div>`;
flush();

const said = [];
for (const type of ['scrollsnapchanging', 'scrollsnapchange', 'scrollend'])
    $('a').addEventListener(type, (e) => said.push(type + (e.snapTargetBlock ? ':' + e.snapTargetBlock.id : '')));
$('a').scrollTop = 210; frames(5);
is($('a').scrollTop, 200, 'at rest on the third');
assert(said.includes('scrollsnapchanging:a2') && said.includes('scrollsnapchange:a2'), 'told: ' + said);
is(said[said.length - 1], 'scrollend', 'the end comes last');
said.length = 0;
$('a').scrollTop = 205; frames(5);
assert(!said.some((t) => t.startsWith('scrollsnapchange:')), 'back on the same one is no change: ' + said);

// A person's scroll does not pass one that says stop.
$('a2').style.scrollSnapStop = 'always';
$('a').scrollTop = 0; frames(5);
const r = $('a').getBoundingClientRect();
wheel(r.left + 50, r.top + 50, 4); frames(80);
assert($('a').scrollTop <= 200, 'stopped at it: ' + $('a').scrollTop);

$('pad').scrollTop = 190; frames(5);
is($('pad').scrollTop, 185, 'less the padding and the margin');

$('q').scrollTop = 100; frames(6);
is([0, 1, 2].map((i) => getComputedStyle($('q' + i)).width), '10px,20px,10px', 'the snapped one knows');

const o = $('in').getBoundingClientRect();
for (let i = 0; i < 6; i++) { wheel(o.left + 20, o.top + 20, 3); frames(20); }
is([$('in').scrollTop, $('out').scrollTop], '50,0', 'contained');
$('in').style.overscrollBehavior = 'auto';
wheel(o.left + 20, o.top + 20, 3); frames(40);
assert($('out').scrollTop > 0, 'let on: ' + $('out').scrollTop);
console.log('scroll snap events ok');
