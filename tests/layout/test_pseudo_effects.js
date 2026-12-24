// ::before and ::after are boxes like any other: transformed, faded, animated.
const $ = (s) => document.querySelector(s), is = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);
document.body.innerHTML = `<style>body{margin:0;background:#fff} div{position:relative;width:100px;height:20px}
  .t::after{content:"";position:absolute;width:20px;height:20px;top:0;left:0;background:rgb(255,0,0);transform:translateX(40px)}
  .o::before{content:"";position:absolute;inset:0;background:rgb(0,0,0);opacity:.5}
  .l::after{content:"";position:absolute;inset:0;background:rgb(0,0,255);transform:scaleX(0);transform-origin:left;transition:transform 400ms linear} .l.on::after{transform:scaleX(1)}
  .s::before{content:"";position:absolute;width:20px;height:20px;background:rgb(0,128,0);animation:go 1s linear infinite} @keyframes go{to{transform:translateX(80px)}}
  .c{counter-reset:n 3} .c::before{content:counter(n, upper-roman) "/" counter(n, lower-alpha)}</style>
  <div class=t></div><div class=o></div><div class=l></div><div class=s></div><div class=c></div>`;
const at = (x, y) => { const p = getPixel(x, y); return [p.r, p.g, p.b].join(); }, of = (s, w) => getComputedStyle($(s), w);
flush(); advanceTime(0); flush();
is([at(10, 10), at(50, 10), at(70, 10)].join(' '), '255,255,255 255,0,0 255,255,255', 'moved by its transform');
assert(Math.abs(getPixel(50, 30).r - 128) <= 2, 'half opaque: ' + at(50, 30));
is([of('.t', '::after').transform, of('.o', '::before').opacity, of('.t', '::after').width, of('.t').transform], 'matrix(1, 0, 0, 1, 40, 0),0.5,20px,none', 'computed');
is([of('.t', '::before').content, of('.c', '::before').content !== 'none'], 'none,true', 'content');
is(at(50, 50), '255,255,255', 'scaled to nothing');

const events = []; for (const t of ['transitionrun', 'transitionend']) $('.l').addEventListener(t, (e) => events.push(e.type + e.pseudoElement + ' ' + e.propertyName));
$('.l').classList.add('on'); flush(); advanceTime(200); flush();
const half = new DOMMatrix(of('.l', '::after').transform).a; assert(half > 0.35 && half < 0.65, 'halfway: ' + half);
is([at(10, 50), at(90, 50)].join(' '), '0,0,255 255,255,255', 'halfway across');
is([$('.l').getAnimations().length, $('.l').getAnimations({ subtree: true }).map((a) => a.effect.pseudoElement)], '0,::after', 'getAnimations');
advanceTime(400); flush(); flush(); is(at(90, 50), '0,0,255', 'and all the way'); is(events, 'transitionrun::after transform,transitionend::after transform', 'events');
$('.l').classList.remove('on'); flush(); advanceTime(600); flush(); flush(); is(at(10, 50), '255,255,255', 'and back');

const x = () => new DOMMatrix(of('.s', '::before').transform).e; const x0 = x(); advanceTime(250); flush(); const x1 = x();
assert(Math.abs(((x1 - x0 + 80) % 80) - 20) < 3, `a quarter of the way on: ${x0} to ${x1}`);
const a = $('.t').animate([{ opacity: 0 }, { opacity: 1 }], { duration: 1000, pseudoElement: '::after' }); advanceTime(500); flush();
assert(Math.abs(of('.t', '::after').opacity - 0.5) < 0.1 && of('.t').opacity === '1', 'animate(): ' + of('.t', '::after').opacity); is(a.effect.pseudoElement, '::after', 'effect');
console.log('pseudo effects ok');
