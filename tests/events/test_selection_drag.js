// Dragging the selected text: in an editing host it moves, telling the page
// deleteByDrag and then insertFromDrop; with Control (Option on macOS), or
// from text that is only read, it is copied.
const root = document.getElementById('root'), sel = getSelection();
const mac = navigator.platform.startsWith('Mac'), copyKey = mac ? ['Alt', { altKey: true }] : ['Control', { ctrlKey: true }];
let log = [];

root.style.cssText = 'font:20px Arial; line-height:30px';
function page(html) {
    root.innerHTML = html;
    log = [];
    for (const type of ['dragstart', 'drop', 'dragend', 'beforeinput', 'input'])
        root.addEventListener(type, note);
    flush();
}
const note = e => log.push(e.type === 'dragend' ? 'dragend ' + e.dataTransfer.dropEffect : e.inputType ? `${e.type} ${e.inputType}` : e.type);
const $ = q => root.querySelector(q);
const textOf = q => { const n = $(q); return n.nodeType === 3 ? n : n.firstChild; };
function select(q, from, to) { sel.setBaseAndExtent(textOf(q), from, textOf(q), to); flush(); }
/// The point at the front of letter `i` of the element's first text.
function at(q, i) {
    const t = textOf(q), r = document.createRange(), end = i >= t.length;
    r.setStart(t, end ? i - 1 : i); r.setEnd(t, end ? i : i + 1);
    const b = r.getBoundingClientRect();
    return [end ? b.right - 1 : b.left + 1, b.top + b.height / 2];
}
function selected() { const b = sel.getRangeAt(0).getBoundingClientRect(); return [b.left + b.width / 2, b.top + b.height / 2]; }
function drag(to, copy) {
    const from = selected();
    mouseDown(...from);
    mouseMove(from[0] + 8, from[1]);
    mouseMove(...to);
    if (copy) keyDown(...copyKey);
    mouseUp(...to);
    if (copy) keyUp(copyKey[0]);
    flush();
}
const same = (got, want, what) => assert(got === want, `${what}\n   gives ${got}\n   not   ${want}`);
const moved = 'dragstart drop beforeinput deleteByDrag input deleteByDrag beforeinput insertFromDrop input insertFromDrop dragend move';

// Within a line, forward and back.
page('<div id="ed" contenteditable="true"><p>one two three</p></div>');
select('p', 0, 4); drag(at('p', 8));
same($('#ed').innerHTML, '<p>two one three</p>', 'a word moved on');
same(log.join(' '), moved, 'the page hears');
document.execCommand('undo'); same($('#ed').innerHTML, '<p>one two three</p>', 'one step to undo');
select('p', 8, 13); drag(at('p', 0)); same($('#ed').innerHTML, '<p>threeone two&nbsp;</p>', 'and back');

// With its looks, to another line; and across lines.
page('<div id="ed" contenteditable="true"><p id="a">x <b>bold</b> y</p><p id="b">12</p></div>');
sel.selectAllChildren($('b')); drag(at('#b', 1));
same($('#ed').innerHTML, '<p id="a">x  y</p><p id="b">1<b>bold</b>2</p>', 'to another line');
page('<div id="ed" contenteditable="true"><p id="a">ab</p><p id="b">cd</p><p id="c">ef</p></div>');
sel.setBaseAndExtent(textOf('#a'), 1, textOf('#b'), 1); flush();
{
    const from = at('#b', 0); mouseDown(...from); mouseMove(from[0] + 8, from[1]); mouseMove(...at('#c', 1)); mouseUp(...at('#c', 1)); flush();
}
same($('#ed').innerHTML, '<p id="a">ad</p><p id="c">eb</p><p id="b">cf</p>', 'two lines');

// Copied with the key.
page('<div id="ed" contenteditable="true"><p>one two</p></div>');
select('p', 0, 3); drag(at('p', 7), true);
same($('#ed').textContent, 'one twoone', 'copied');
same(log.join(' '), 'dragstart drop beforeinput insertFromDrop input insertFromDrop dragend copy', 'and nothing is deleted');

// Between hosts, into a field, and out of text that is only read.
page('<div id="ed" contenteditable="true"><p>one <i>two</i></p></div><div id="to" contenteditable="true"><p>ab</p></div><input id="f" value="cd" style="font:20px Arial"><div id="read">just text</div>');
sel.selectAllChildren($('i')); drag(at('#to p', 1));
same($('#ed').innerHTML + $('#to').innerHTML, '<p>one </p><p>a<i>two</i>b</p>', 'to another host');
// (dragend is told to the element the drag began in, which the move took out.)
same(log.join(' '), moved.replace(' dragend move', ''), 'and the page hears');
assert(document.activeElement === $('#to'), 'the focus goes along');
sel.setBaseAndExtent(textOf('#ed p'), 0, textOf('#ed p'), 3); flush();
{ const b = $('#f').getBoundingClientRect(); drag([b.left + 3, b.top + b.height / 2]); }
same($('#f').value, 'onecd', 'into a field'); assert($('#ed').textContent.trim() === '', 'it moved: ' + $('#ed').innerHTML);
log = []; select('#read', 0, 4); drag(at('#to p', 0));
same($('#to').textContent, 'justatwob', 'read text is copied'); same($('#read').textContent, 'just text', 'and stays');

// On itself, and where nothing is edited, nothing happens.
page('<div id="ed" contenteditable="true"><p>one two three</p></div><div id="no">no</div>');
select('p', 0, 7); drag(at('p', 6)); same($('#ed').innerHTML, '<p>one two three</p>', 'on itself');
same(String(sel), 'one two', 'still selected');
drag(at('#no', 1)); same($('#ed').innerHTML + $('#no').innerHTML, '<p>one two three</p>no', 'on text that is only read');

// A cancelled delete copies; a cancelled dragstart is no drag.
page('<div id="ed" contenteditable="true"><p>one two</p></div>');
$('#ed').addEventListener('beforeinput', e => { if (e.inputType === 'deleteByDrag') e.preventDefault(); });
select('p', 0, 3); drag(at('p', 7)); same($('#ed').textContent, 'one twoone', 'a cancelled delete');
page('<div id="ed" contenteditable="true"><p>one two</p></div>');
$('#ed').addEventListener('dragstart', e => e.preventDefault());
select('p', 0, 3); drag(at('p', 7)); same($('#ed').textContent, 'one two', 'a cancelled dragstart');

// What the drag carries.
page('<div id="ed" contenteditable="true"><p>a <b>b</b></p></div>');
let carried;
$('#ed').addEventListener('dragstart', e => { carried = [e.dataTransfer.getData('text/plain'), e.dataTransfer.getData('text/html'), e.dataTransfer.effectAllowed].join(' '); });
sel.selectAllChildren($('b')); drag(at('p', 0)); same(carried, 'b <b>b</b> copyMove', 'its data');

// Pressed and let go, the selection gives way to a caret; not before.
page('<div id="ed" contenteditable="true"><p>one two</p></div>');
select('p', 0, 7);
mouseDown(...at('p', 3)); assert(!sel.isCollapsed, 'held while the button is down');
mouseUp(...at('p', 3)); assert(sel.isCollapsed && sel.focusOffset === 3, 'a caret after: ' + sel.focusOffset);

root.innerHTML = '';
