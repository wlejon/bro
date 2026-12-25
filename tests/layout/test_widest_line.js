// A box as wide as its content is as wide as its widest line, where a <br> or a
// kept newline ends the lines, also inside inline boxes, and one whose lines may
// not break anywhere else keeps that width in a narrower place (htmlayout,
// layout/formatting_intrinsic.cpp).
document.body.innerHTML = '<div id=place style="position:absolute;font:20px/24px sans-serif"></div>';
const place = document.getElementById('place');
const size = (html, css, room = 900) => {
    place.style.width = room + 'px';
    place.innerHTML = `<span id=box style="display:inline-block;${css}">${html}</span>`;
    const r = document.getElementById('box').getBoundingClientRect();
    return { width: r.width, lines: Math.round(r.height / 24) };
};
const near = (a, b) => Math.abs(a - b) < 0.6;
const widest = size('<i>aaaa</i> <i>bbbb</i> cccc', 'white-space:nowrap').width;

const cases = [
    ['<i>aaaa</i> <i>bbbb</i> cccc<br><i>bb</i><br>cc', 'normal'],
    ['<i>aaaa</i> <i>bbbb</i> cccc<br><i>bb</i><br>cc', 'nowrap'],
    ['bb<br><i>aaaa</i> <i>bbbb</i> cccc<br>cc', 'nowrap'],
    ['<i>aaaa</i> <i>bbbb</i> cccc\n<i>bb</i>\ncc', 'pre'],
    ['<i>aaaa</i> <i>bbbb</i> cccc\n<i>bb</i>\ncc', 'pre-wrap'],
    ['<i>aaaa</i>  <i>bbbb</i> cccc \n <i>bb</i> \n cc', 'pre-line'],
    ['<b>b<br></b><i>aaaa</i> <i>bbbb</i> cccc<br>cc', 'normal'],
    ['b<span><br><i>aaaa</i> <i>bbbb</i> cc</span>cc<span><br>cc</span>', 'normal'],
];
for (const [html, space] of cases) {
    const wide = size(html, 'white-space:' + space);
    assert(near(wide.width, widest) && wide.lines === 3, `${space} ${html}: ${JSON.stringify(wide)}, not ${widest}`);
    if (space !== 'nowrap' && space !== 'pre') continue;
    const narrow = size(html, 'white-space:' + space, 40);
    assert(near(narrow.width, widest) && narrow.lines === 3, `${space} in 40: ${JSON.stringify(narrow)}, not ${widest}`);
}

// White space beside a line's end takes no room and pushes no word down.
for (const [html, space] of [['aaaa bbbb \n cc', 'pre-line'], ['aaaa bbbb \n <i>cc</i>', 'pre-line'], ['aaaa bbbb <br> cc', 'normal'],
    ['aaaa <b>bbbb </b><br> cc', 'normal']]) {
    const got = size(html, 'white-space:' + space);
    assert(got.lines === 2, `${space} ${html}: two lines, not ${got.lines}`);
}

// An inline box's edges are on its first line and on its last.
const edged = size('a<span style="padding:0 30px">b<br>cccccccccccc<br>d</span>e', '').width;
assert(near(edged, size('cccccccccccc', '').width), 'the line between has no edge: ' + edged);
console.log('widest line OK');
