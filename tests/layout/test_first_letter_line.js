// ::first-letter, ::first-line and initial-letter (htmlayout, layout/inline_features.cpp).
document.body.innerHTML = `<style>
body{margin:0} p{margin:0;width:300px;font:20px/24px sans-serif;text-align:left;color:rgb(0,0,0)}
#drop::first-letter{float:left;font-size:60px;line-height:60px;color:rgb(200,0,0);padding:0 6px;margin-right:4px}
#flow::first-letter{font-size:40px;margin-left:10px}
#line::first-line{font-size:30px;text-transform:uppercase;color:rgb(0,0,200)}
#init::first-letter{initial-letter:3}
#wrap::first-letter{font-size:40px}
#gone.on::first-letter{font-size:50px}
</style>
${['plain', 'drop', 'flow', 'line', 'init', 'gone'].map((id) => `<p id=${id}>“Once upon a time there was a small engine that laid out text, one line after another, until the page was full.</p>`).join('')}
<div id=wrap><p id=inner>Nested text takes the letter of the box around it.</p><p id=next>And this does not.</p></div>`;
flush();
const $ = (id) => document.getElementById(id);
const rect = (id, from, to) => {
    const r = document.createRange();
    r.setStart($(id).firstChild, from);
    r.setEnd($(id).firstChild, to);
    const b = r.getBoundingClientRect(), p = $(id).getBoundingClientRect();
    return { left: b.left - p.left, top: b.top - p.top, width: b.width, height: b.height };
};
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a} is not ${b}`);
const show = (v) => JSON.stringify(v);

// The quotation mark belongs to the letter: both are large, and the text goes
// around them for the height of the float.
const cap = rect('drop', 0, 2), beside = rect('drop', 2, 3);
assert(cap.height > 50 && cap.width > rect('plain', 0, 2).width * 2, 'a large letter ' + show(cap));
near(cap.left, 6, 1, 'its padding');
assert(beside.left >= cap.left + cap.width + 9 && beside.height < 30, 'text beside it ' + show(beside));
near(rect('drop', 2, 3).top, rect('plain', 2, 3).top, 1, 'on the first line');
assert(getComputedStyle($('drop'), '::first-letter').color === 'rgb(200, 0, 0)', 'its computed colour');
assert(getComputedStyle($('drop'), '::first-letter').fontSize === '60px', 'its computed size');
assert(getComputedStyle($('plain'), '::first-letter').color === 'rgb(0, 0, 0)', 'the element\'s own, with no rule');

// In flow it only takes its own room.
near(rect('flow', 0, 1).left, 10, 1, 'its margin');
assert(rect('flow', 2, 3).height < rect('flow', 0, 2).height, 'one large letter ' + show(rect('flow', 0, 2)));

// The first line is set larger, so it ends sooner, and the rest is as ever.
assert(rect('line', 0, 4).height > rect('line', 60, 64).height, 'a larger first line');
assert($('line').getBoundingClientRect().height >= $('plain').getBoundingClientRect().height, 'no shorter');
assert(getComputedStyle($('line'), '::first-line').color === 'rgb(0, 0, 200)', 'its computed colour');
assert(getComputedStyle($('line')).color === 'rgb(0, 0, 0)', 'not the element\'s');

// An initial letter three lines deep: three lines start beside it, the fourth does not.
const initial = rect('init', 0, 2);
assert(initial.width > rect('plain', 0, 2).width * 2.5, 'an initial ' + show(initial));
const all = document.createRange();
all.selectNodeContents($('init'));
const left = $('init').getBoundingClientRect().left, top0 = $('init').getBoundingClientRect().top;
const starts = [1e9, 1e9, 1e9, 1e9];
for (const r of all.getClientRects()) {
    if (r.height > 40) continue;
    const at = Math.round((r.top - top0) / 24);
    if (at < 4) starts[at] = Math.min(starts[at], r.left - left);
}
assert(starts.slice(0, 3).every((x) => x > initial.width * 0.9 && x < 1e9), 'three lines beside it ' + show(starts));
near(starts[3], 0, 1, 'the fourth under it');

// The first formatted line of a box may be its first child's.
assert(rect('inner', 0, 1).height > 35 && rect('next', 0, 1).height < 30, 'the first child\'s letter');

// It comes and goes with the selector.
const was = rect('gone', 0, 2).height;
$('gone').className = 'on';
flush();
assert(rect('gone', 0, 2).height > was * 1.8, 'on');
$('gone').className = '';
flush();
near(rect('gone', 0, 2).height, was, 0.01, 'off again');
console.log('first-letter and first-line ok');
