// The DOM inspector panel's engine side (engine/inspector.h), as
// system/inspector.html drives it through __bro.inspector: opening it docks
// it beside the page and narrows the content area, the tree numbers the
// app's elements for selection, and a selected element the page then
// removes and frees reads as nothing selected.
//
// The selection was a raw Element*, checked by walking parentElement() up
// from it: once the page freed the element, that walk read freed memory.

const insp = __bro.inspector;
document.body.innerHTML = '<div id="a"><span id="b">x</span></div><p id="c">y</p>';
flush();

const startWidth = window.innerWidth;
assert(insp.getLayout().visible === false, 'the inspector starts closed');
insp.toggle();
flush();
const open = insp.getLayout();
assert(open.visible === true && open.dock === 'right', 'toggle opens it docked right');
assert(window.innerWidth === startWidth - open.width,
       'the content area narrows by the panel: ' + window.innerWidth + ' vs ' + startWidth + ' - ' + open.width);

insp.setSize(400);
flush();
assert(insp.getLayout().width === 400 && window.innerWidth === startWidth - 400, 'setSize resizes the dock');
insp.setDock('bottom');
flush();
assert(insp.getLayout().dock === 'bottom' && window.innerWidth === startWidth, 'docked at the bottom, full width');
insp.setDock('right');
flush();

// The tree: html > (head, body > (div#a > span#b, p#c)).
const tree = insp.getAppTree(-1);
assert(tree && tree.tag.toLowerCase() === 'html', 'the tree is rooted at <html>');
let spanId = -1;
(function find(n) {
    if (n.idAttr === 'b') spanId = n.id;
    for (const k of n.children || []) find(k);
})(tree);
assert(spanId >= 0, 'span#b is numbered in the tree');

insp.select(spanId);
const sel = insp.getSelected();
assert(sel && sel.idAttr === 'b' && sel.id === spanId, 'select(id) selects span#b');

// The page removes and frees the selected element.
document.getElementById('a').remove();
document.body.innerHTML = '<p>replaced</p>';
for (let i = 0; i < 4; i++) advanceTime(16);
assert(insp.getSelected() === null, 'a freed selection reads as nothing selected');
assert(insp.getAppChildren(spanId).length === 0, 'a freed node has no children to list');

insp.toggle();
flush();
assert(insp.getLayout().visible === false && window.innerWidth === startWidth, 'toggle closes it');

console.log('test_inspector OK');
