// What a scroll or view timeline is measured in: the scroller of the axis and
// of the containing block, sticky subjects, and which element a --name is.

const style = document.createElement('style');
style.textContent = `
  @keyframes wide { from { width: 0px } to { width: 200px } }
  .port { height: 500px; overflow: auto; }
  .space { height: 550px; }
  .named { width: 10px; height: 10px; animation: wide linear; animation-timeline: --t; }
  .roll { width: 100px; height: 100px; overflow: hidden; }
  .roll > div { height: 300px; }
`;
document.head.appendChild(style);
const root = document.getElementById('root');
const $ = (id) => document.getElementById(id);
const show = (html) => { root.innerHTML = html; flush(); };
const near = (v, want, msg) => assert(Math.abs(v - want) < 0.05, `${msg}: expected ${want}, got ${v}`);
const throws = (fn) => { try { fn(); } catch (e) { return e.name; } return ''; };

// --- units ------------------------------------------------------------------
{
    const p = CSS.percent(25);
    assert(p instanceof CSSUnitValue && p.value === 25 && p.unit === 'percent' && String(p) === '25%', 'CSS.percent');
    assert(CSS.px(3).unit === 'px' && CSS.Hz(1).unit === 'hz', 'CSS.px, CSS.Hz');
    assert(throws(() => CSS.px(NaN)) === 'TypeError', 'a finite number');
}

// --- the scroller of an axis ------------------------------------------------
{
    show(`<div id="outer" style="overflow-x:scroll;overflow-y:clip;width:100px;height:100px">
            <div id="inner" style="overflow-x:clip;overflow-y:scroll;width:200px;height:100px">
              <div id="it" style="width:20px;height:200px"></div></div></div>`);
    assert(new ViewTimeline({ subject: $('it'), axis: 'y' }).source === $('inner'), 'the one that scrolls down');
    assert(new ViewTimeline({ subject: $('it'), axis: 'x' }).source === $('outer'), 'the one that scrolls across');
    assert(new ScrollTimeline({ source: $('inner'), axis: 'x' }).currentTime === null, 'none along an axis that does not scroll');
    $('it').style.display = 'none';
    assert(new ViewTimeline({ subject: $('it') }).source === null, 'and none for a subject with no box');
}

// --- absolutely positioned --------------------------------------------------
{
    show(`<div id="port" class="port" style="position:relative"><div class="space"></div>
            <div id="between" style="height:200px;overflow:auto"><div style="height:300px"></div>
              <div id="it" style="position:absolute;top:600px;left:0;width:100px;height:100px"></div></div>
            <div class="space"></div></div>`);
    $('between').scrollTop = 50;
    flush();
    const view = new ViewTimeline({ subject: $('it') });
    assert(view.source === $('port'), 'it scrolls with its containing block');
    near(view.startOffset.value, 100, 'from');
    near(view.endOffset.value, 700, 'to');
}

// --- sticky -----------------------------------------------------------------
function sticky(css, spaceCss = '') {
    show(`<div id="port" class="port"><div class="space"></div><div class="space" style="${spaceCss}">
            <div style="height:150px"></div><div style="position:sticky;${css}">
              <div id="it" style="position:relative;top:50px;height:100px"></div></div></div>
            <div class="space"></div></div>`);
    const view = new ViewTimeline({ subject: $('it') });
    const at = (range) => {
        const anim = $('it').animate({ opacity: [0, 1] }, { timeline: view, rangeStart: range + ' 0%', rangeEnd: range + ' 100%', fill: 'both' });
        // Where the range begins and ends, found by its progress.
        const edge = (done) => {
            let lo = 0, hi = 1150;
            for (let i = 0; i < 14; ++i) {
                const mid = (lo + hi) / 2;
                $('port').scrollTop = mid;
                flush();
                if (done(anim.effect.getComputedTiming().progress)) hi = mid; else lo = mid;
            }
            return hi;
        };
        const found = [edge((p) => p > 0), edge((p) => p >= 1)];
        anim.cancel();
        return found;
    };
    return { view, at };
}
{
    // Stuck to the end edge while it enters, to the start edge after.
    let s = sticky('top:375px;bottom:-125px;height:200px');
    near(s.view.startOffset.value, 100, 'stuck above its place as it enters');
    near(s.view.endOffset.value, 1050, 'and below it as it leaves');
    const [from, to] = s.at('contain');
    assert(Math.abs(from - 550) < 1 && Math.abs(to - 950) < 1, 'contain: ' + [from, to]);

    // Its containing block ends before the sticky box is done.
    s = sticky('top:300px;bottom:-100px;height:200px', 'height:400px');
    near(s.view.startOffset.value, 100, 'room above');
    near(s.view.endOffset.value, 900, 'the little room below');
}

// --- names ------------------------------------------------------------------
{
    const width = () => parseFloat(getComputedStyle($('it')).width);
    const roll = (id, y) => { $(id).scrollTop = y; flush(); };
    show(`<div id="it" class="named"></div>
          <div id="a" class="roll" style="scroll-timeline-name:--t"><div></div></div>
          <div id="b" class="roll" style="scroll-timeline-name:--t"><div></div></div>`);
    roll('a', 100);
    roll('b', 50);
    near(width(), 50, 'the last of the name in the document');
    $('b').style.timelineScope = '--t';
    flush();
    near(width(), 100, 'not one kept in a scope of its own');
    $('a').style.scrollTimelineName = 'none';
    flush();
    near(width(), 10, 'and none');

    show(`<div style="timeline-scope:--t"><div id="it" class="named"></div></div>
          <div id="a" class="roll" style="scroll-timeline-name:--t"><div></div></div>`);
    roll('a', 100);
    near(width(), 10, 'a scope is as far as the search goes');
}

// --- ViewTimeline's inset, getCurrentTime -----------------------------------
{
    show(`<div id="port" class="port" style="height:200px"><div style="height:800px"></div>
            <div id="it" style="height:100px"></div><div style="height:800px"></div></div>`);
    const it = $('it');
    for (const inset of ['1em 2em', '1vw', 'go fish', '1 2', '1px 2px 3px', [], [CSS.rad(1)], [CSS.px(1), CSS.px(1), CSS.px(1)]])
        assert(throws(() => new ViewTimeline({ subject: it, inset })) === 'TypeError', 'refused: ' + inset);
    for (const inset of ['auto', '10px', '10% 20%', [CSS.px(10)], ['auto', CSS.percent(20)]])
        assert(throws(() => new ViewTimeline({ subject: it, inset })) === '', 'taken: ' + inset);
    const view = new ViewTimeline({ subject: it });
    $('port').scrollTop = 650;
    flush();
    near(view.getCurrentTime('entry').value, 50, 'half way in');
    near(view.getCurrentTime('scroll').value, 650 / 1500 * 100, 'of the scrolling');
    near(view.getCurrentTime().value, view.currentTime.value, 'without a range');
    assert(view.getCurrentTime('gibberish') === null, 'an unknown range');
}

root.innerHTML = '';
