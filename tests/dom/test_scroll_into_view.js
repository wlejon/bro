// Element.scrollIntoView(): scroll the scrollable ancestors so the element is
// visible. Vertical only — element-level horizontal scrolling does not exist.

const root = document.getElementById('root');

let rows = '';
for (let i = 0; i < 40; i++) rows += '<div id="r' + i + '" style="height:30px">row ' + i + '</div>';
root.innerHTML = '<div id="box" style="height:120px;overflow:auto">' + rows + '</div>';
flush();

const box = document.getElementById('box');
assert(box.scrollTop === 0, 'starts unscrolled');

// Default alignment is "start": the element's top meets the container's top.
document.getElementById('r20').scrollIntoView();
flush();
let br = box.getBoundingClientRect();
let tr = document.getElementById('r20').getBoundingClientRect();
assert(box.scrollTop > 0, 'scrollIntoView scrolled the container');
assert(Math.abs(tr.top - br.top) <= 3, 'start-aligned: r20 top at the container top');

// "nearest" leaves an already-visible element alone.
const held = box.scrollTop;
document.getElementById('r21').scrollIntoView({ block: 'nearest' });
flush();
assert(box.scrollTop === held, 'nearest does not move a visible element');

// "end" puts the element's bottom at the container's bottom.
document.getElementById('r30').scrollIntoView({ block: 'end' });
flush();
br = box.getBoundingClientRect();
tr = document.getElementById('r30').getBoundingClientRect();
assert(Math.abs(tr.bottom - br.bottom) <= 4, 'end-aligned: r30 bottom at the container bottom');

// "center" splits the difference.
document.getElementById('r10').scrollIntoView({ block: 'center' });
flush();
br = box.getBoundingClientRect();
tr = document.getElementById('r10').getBoundingClientRect();
assert(Math.abs((tr.top + tr.height / 2) - (br.top + br.height / 2)) <= 4,
       'center-aligned: r10 centered in the container');

// scrollIntoView(false) is the legacy spelling of block: "end".
box.scrollTop = 0;
flush();
document.getElementById('r15').scrollIntoView(false);
flush();
br = box.getBoundingClientRect();
tr = document.getElementById('r15').getBoundingClientRect();
assert(Math.abs(tr.bottom - br.bottom) <= 4, 'scrollIntoView(false) aligns to the end');

// A container that does not clip is not scrolled.
root.innerHTML = '<div id="plain" style="height:120px">' + rows + '</div>';
flush();
document.getElementById('r20').scrollIntoView();
flush();
assert(document.getElementById('plain').scrollTop === 0,
       'overflow:visible container is left alone');

// An outer scroller brings the element into view as the inner one shows it,
// not the whole inner scroller: a short panel in a tall one, its row shown by
// the panel's own scroll, leaves the outer one where it was.
root.innerHTML = '<div id="outer" style="height:200px; overflow:auto"><div style="height:150px"></div>' +
    '<div id="inner" style="height:120px; overflow:auto">' + rows + '</div><div style="height:400px"></div></div>';
flush();
const outer = document.getElementById('outer');
document.getElementById('r1').scrollIntoView({ block: 'nearest' });
flush();
const r1 = document.getElementById('r1').getBoundingClientRect();
const ob = outer.getBoundingClientRect();
assert(r1.top >= ob.top - 1 && r1.bottom <= ob.bottom + 1, `nested: the row is in the outer view (${r1.top}..${r1.bottom} in ${ob.top}..${ob.bottom})`);
assert(outer.scrollTop <= 12, `nested: the outer one scrolled only to show the row (10), not the whole panel (70): ${outer.scrollTop}`);

// scroll-padding narrows the view a box is shown in (a header over the top, a
// fade over the foot); scroll-margin widens what is shown.
root.innerHTML = '<div id="padded" style="height:120px; overflow:auto; scroll-padding: 20px 0 30px">' + rows + '</div>';
flush();
const padded = document.getElementById('padded');
document.getElementById('r10').scrollIntoView({ block: 'nearest' });
flush();
let pb = padded.getBoundingClientRect(), rr = document.getElementById('r10').getBoundingClientRect();
assert(Math.abs(rr.bottom - (pb.bottom - 30)) <= 2, `scroll-padding-bottom: the row ends 30px above the foot (${pb.bottom - rr.bottom})`);
document.getElementById('r2').scrollIntoView();
flush();
pb = padded.getBoundingClientRect(); rr = document.getElementById('r2').getBoundingClientRect();
assert(Math.abs(rr.top - (pb.top + 20)) <= 2, `scroll-padding-top: start-aligned 20px below the top (${rr.top - pb.top})`);
document.getElementById('r20').style.scrollMarginTop = '10px';
document.getElementById('r20').scrollIntoView();
flush();
pb = padded.getBoundingClientRect(); rr = document.getElementById('r20').getBoundingClientRect();
assert(Math.abs(rr.top - (pb.top + 30)) <= 2, `scroll-margin-top adds to it (${rr.top - pb.top})`);

root.innerHTML = '';
