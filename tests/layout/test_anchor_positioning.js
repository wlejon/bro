// CSS anchor positioning: anchor(), anchor-size(), position-area, fallbacks and
// @position-try, following an anchor in another scroller, position-visibility,
// and a popover's implicit anchor. Rects, paint and hit testing agree.

const css = `
  body { margin: 0; background: rgb(0, 0, 0) }
  #sc { position: absolute; left: 100px; top: 100px; width: 200px; height: 200px; overflow: auto; background: rgb(0, 0, 255) }
  #a { anchor-name: --a; margin: 100px 0 0 40px; width: 60px; height: 20px }
  .held { position: absolute; position-anchor: --a; height: 10px }
  #tip { left: anchor(right); top: calc(anchor(top) + 5px); width: anchor-size(width); background: rgb(255, 0, 0) }
  #area { position-area: bottom center; width: 20px }
  #mid { bottom: anchor(top); justify-self: anchor-center; width: 30px }
  #none { left: anchor(--none left, 7px); top: 3px; width: 5px }
  @position-try --aside { left: 400px; top: 30px; bottom: auto }
  #try { left: anchor(left); bottom: anchor(top); width: 10px; height: 150px; position-try-fallbacks: --aside }
  #b { position: absolute; box-sizing: border-box; left: 500px; top: 200px; width: 80px; height: 30px }
  #p { inset: auto; margin: 0; border: 0; padding: 0; width: 50px; height: 25px; left: anchor(left); top: anchor(bottom) }`;
document.body.innerHTML = `<style>${css}</style>
  <div id=sc><div id=a></div><div style="height: 600px"></div></div>
  <div id=tip class=held></div><div id=area class=held></div><div id=mid class=held></div>
  <div id=none class=held></div><div id=try class=held></div>
  <button id=b popovertarget=p></button><div id=p popover></div>`;
flush();

const $ = id => document.getElementById(id);
const at = (id, x, y, why) => {
    const r = $(id).getBoundingClientRect();
    assert(Math.abs(r.left - x) < 0.1 && Math.abs(r.top - y) < 0.1, `${why}: #${id} at ${r.left},${r.top}, not ${x},${y}`);
};
const px = (x, y) => {
    const img = frameImage();
    const i = (y * img.width + x) * 4;
    return [img.data[i], img.data[i + 1], img.data[i + 2]].join();
};

// The anchor: 140..200 by 200..220.
at('a', 140, 200, 'the anchor');
at('tip', 200, 205, 'by its sides');
assert($('tip').getBoundingClientRect().width === 60, 'as wide as the anchor');
at('area', 160, 220, 'the area under it, centred');
at('mid', 155, 190, 'centred over it');
at('none', 7, 3, 'an anchor there is not gives the fallback');
at('try', 140, 50, 'room above: its own style');
assert(CSS.supports('position-area', 'top left') && CSS.supports('left', 'anchor(--x right, 4px)'), 'supported');

// The anchor's scroller takes them along, though it does not hold them.
$('sc').scrollTop = 40;
flush();
at('tip', 200, 165, 'follows the scroll');
at('area', 160, 180, 'follows the scroll');
assert(px(230, 170) === '255,0,0' && px(230, 208) === '0,0,255', `painted there (${px(230, 170)}, ${px(230, 208)})`);
assert(document.elementFromPoint(230, 170) === $('tip'), 'and hit there');

// 150px no longer fit over an anchor at 140: the @position-try rule does.
$('sc').scrollTop = 60;
flush();
at('try', 400, 30, 'the fallback fits');
$('sc').scrollTop = 0;
flush();
at('try', 140, 50, 'and its own place again');

// Scrolled out of sight, the anchor takes what hangs on it out too.
$('sc').scrollTop = 150;
flush();
assert(px(230, 60) === '0,0,0', `hidden with its anchor (${px(230, 60)})`);
assert(document.elementFromPoint(230, 60) !== $('tip'), 'and not hit');
$('sc').scrollTop = 0;
flush();
at('tip', 200, 205, 'back');
assert(px(230, 210) === '255,0,0', 'and shown');

// Moved by layout, it is followed too.
$('a').style.marginLeft = '60px';
flush();
at('tip', 220, 205, 'the anchor moved');

// The button that opened a popover is its anchor.
$('b').click();
flush();
at('p', 500, 230, 'under its invoker');
console.log('test_anchor_positioning: OK');
