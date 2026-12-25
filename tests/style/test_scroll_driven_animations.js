// Scroll-driven animations: animation-timeline with scroll(), view() and named
// timelines, animation-range, range names in @keyframes, and ScrollTimeline /
// ViewTimeline from script. Every value follows the scroll position alone.

const style = document.createElement('style');
style.textContent = `
  @keyframes fade { from { opacity: 0 } to { opacity: 1 } }
  @keyframes inout {
    entry 0% { opacity: 0 } entry 100% { opacity: 1 }
    exit 0% { opacity: 1 } exit 100% { opacity: 0.5 }
  }
  #wrap { timeline-scope: --far; }
  #s { width: 100px; height: 100px; overflow: auto; scroll-timeline: --near block; }
  .b { width: 20px; height: 0; }
  .far { animation: fade linear both; animation-timeline: --far; }
  #s2 { width: 100px; height: 100px; overflow: auto; scroll-timeline-name: --far; }
  #near { animation: fade linear both; animation-timeline: scroll(); }
  #named { animation: fade linear both; animation-timeline: --near; }
  #named::before { content: ""; animation: fade linear both; animation-timeline: --near; }
  #box, #box2, #box3 { height: 50px; }
  #box { animation: fade linear both; animation-timeline: view(); }
  #box2 { margin-top: -50px; animation: fade linear both; animation-timeline: view(); animation-range: entry; }
  #box3 { margin-top: -50px; animation: inout linear both; animation-timeline: view(); }
`;
document.head.appendChild(style);

const root = document.getElementById('root');
root.innerHTML = `<div id="wrap">
  <div id="f" class="b far"></div>
  <div id="s"><div id="near" class="b"></div><div id="named" class="b"></div>
    <div style="height:200px"></div><div id="box"></div><div id="box2"></div><div id="box3"></div>
    <div style="height:250px"></div></div>
  <div id="s2"><div style="height:300px"></div></div></div>
  <div id="js" class="b"></div>`;
const $ = (id) => document.getElementById(id);
const op = (id, pseudo) => parseFloat(getComputedStyle($(id), pseudo).opacity);
const near = (v, want, msg) => assert(Math.abs(v - want) < 0.01, `${msg}: expected ${want}, got ${v}`);
const scroll = (id, y) => { $(id).scrollTop = y; flush(); };
flush();

near(op('near'), 0, 'scroll() at the top');
scroll('s', 100);   // of 400
near(op('near'), 0.25, 'scroll() at a quarter');
near(op('named'), 0.25, 'an ancestor\'s named timeline');
near(op('named', '::before'), 0.25, 'and on ::before');
near(op('box'), 0, 'view(): about to enter');
scroll('s', 125);
near(op('box'), 25 / 150, 'view() covers entry to exit');
near(op('box2'), 0.5, 'animation-range: entry');
near(op('box3'), 0.5, 'a keyframe placed by entry');
scroll('s', 225);
near(op('box2'), 1, 'past its range, filled');
near(op('box3'), 0.75, 'a keyframe placed by exit');
scroll('s', 400);
near(op('near'), 1, 'at the end');
scroll('s2', 100);  // of 200
near(op('f'), 0.5, 'a timeline lifted by timeline-scope');

// The clock moves none of them.
advanceTime(500);
near(op('f'), 0.5, 'time passes, the animation does not');

const css = $('near').getAnimations()[0];
assert(css.timeline instanceof ScrollTimeline && css.timeline.source === $('s'), 'its timeline is a ScrollTimeline of the scroller');
assert($('box').getAnimations()[0].timeline instanceof ViewTimeline, 'view() is a ViewTimeline');

// From script.
scroll('s', 200);
const tl = new ScrollTimeline({ source: $('s'), axis: 'block' });
assert(tl instanceof AnimationTimeline && tl.currentTime.value === 50 && tl.currentTime.unit === 'percent', 'ScrollTimeline.currentTime');
let finishes = 0;
const anim = $('js').animate([{ opacity: 0 }, { opacity: 1 }], { timeline: tl, fill: 'both' });
anim.onfinish = () => { finishes++; };
flush();
near(op('js'), 0.5, 'animate({ timeline })');
assert(anim.timeline === tl, 'Animation.timeline is the one given');
near(anim.currentTime.value, 50, 'Animation.currentTime in percent');
near(anim.effect.getComputedTiming().progress, 0.5, 'computed progress');
anim.rangeStart = '100px';
anim.rangeEnd = { rangeName: null, offset: '300px' };
scroll('s', 250);
near(op('js'), 0.75, 'rangeStart / rangeEnd as lengths');
scroll('s', 400);
assert(anim.playState === 'finished', 'finished past its range');
assert(waitUntil(() => finishes === 1), 'finish fires');
scroll('s', 150);
assert(anim.playState === 'running', 'and running again when scrolled back');
near(op('js'), 0.25, 'value after scrolling back');
let threw = false;
try { anim.currentTime = 10; } catch (e) { threw = e instanceof TypeError; }
assert(threw, 'milliseconds are refused on a scroll timeline');

const view = new ViewTimeline({ subject: $('box'), inset: '10px' });
assert(view.subject === $('box') && view.source === $('s'), 'ViewTimeline subject and source');
near(view.startOffset.value, 110, 'startOffset with the inset');
near(view.endOffset.value, 240, 'endOffset with the inset');

// Back on the clock.
anim.timeline = document.timeline;
assert(anim.timeline === document.timeline && typeof anim.currentTime === 'number', 'back on document.timeline');
anim.cancel();
