// `detail` counts the presses of a streak, on mousedown and mouseup as on click, in the page and in a frame.
document.body.innerHTML = '<div id="a" style="position:absolute;left:10px;top:10px;width:80px;height:40px"></div><iframe id="f" style="position:absolute;left:10px;top:100px;width:200px;height:80px;border:0"></iframe>';
const frame = document.getElementById('f');
frame.srcdoc = '<body style="margin:0"><div id="b" style="width:100px;height:60px"></div>';
assert(waitUntil(() => frame.contentDocument && frame.contentDocument.getElementById('b')), 'the frame is there');
flush();
for (const [el, x, y] of [[document.getElementById('a'), 30, 30], [frame.contentDocument.getElementById('b'), 40, 130]]) {
    const got = [];
    for (const t of ['mousedown', 'mouseup', 'click', 'dblclick']) el.addEventListener(t, (e) => got.push(t + e.detail));
    click(x, y); click(x, y); click(x, y);
    assert(got.join(' ') === 'mousedown1 mouseup1 click1 mousedown2 mouseup2 click2 dblclick2 mousedown3 mouseup3 click3', `${el.id}: ${got.join(' ')}`);
    advanceTime(2000); got.length = 0; click(x, y);
    assert(got.join(' ') === 'mousedown1 mouseup1 click1', `${el.id}, later: ${got.join(' ')}`);
}
console.log('PASS');
