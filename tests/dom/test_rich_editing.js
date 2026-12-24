// Editing paragraphs, lists and formats in a contenteditable, by keys and by
// document.execCommand, as the editors people write for browsers expect it.
//
// Each case is a document with the selection written into it: [ ] round what
// is selected, | for a caret. The same marks are read back.
const root = document.getElementById('root'), sel = getSelection();
let ed;

function set(html, attrs = '') {
    root.innerHTML = `<div id="ed" contenteditable="true" style="width:400px;font:16px Arial" ${attrs}></div>`;
    ed = document.getElementById('ed'); ed.innerHTML = html; ed.focus();
    const at = {}, walk = document.createTreeWalker(ed, NodeFilter.SHOW_TEXT), texts = []; while (walk.nextNode()) texts.push(walk.currentNode);
    for (const t of texts) for (let i; (i = t.data.search(/[[\]|]/)) >= 0;) { at[t.data[i]] = [t, i]; t.data = t.data.slice(0, i) + t.data.slice(i + 1); }
    for (const k in at) if (!at[k][0].data) { const t = at[k][0], p = t.parentNode, i = [...p.childNodes].indexOf(t); t.remove(); at[k] = [p, i]; }
    const a = at['|'] ?? at['['] ?? [ed, 0], b = at['|'] ?? at[']'] ?? a; sel.setBaseAndExtent(...a, ...b); flush();
}
function get() {
    const put = (n, o, c) => { if (n.nodeType === 3) n.data = n.data.slice(0, o) + c + n.data.slice(o); else n.insertBefore(document.createTextNode(c), n.childNodes[o] ?? null); };
    const r = sel.getRangeAt(0), [sc, so, ec, eo] = [r.startContainer, r.startOffset, r.endContainer, r.endOffset], c = r.collapsed; if (!c) put(ec, eo, ']'); put(sc, so, c ? '|' : '[');
    return ed.innerHTML.replaceAll('&nbsp;', '_');
}
function is(before, act, after, attrs) { set(before, attrs); act(); flush(); const got = get(); assert(got === after, `${before}\n   gives ${got}\n   not   ${after}`); }
const key = (k, m) => () => { keyDown(k, m); keyUp(k, m); }, cmd = (...a) => () => { document.execCommand(a[0], false, a[1]); }, type = s => () => { for (const c of s) textInput(c); }, all = (...f) => () => f.forEach(g => g());
const mac = navigator.platform.startsWith('Mac'), prim = mac ? { metaKey: true } : { ctrlKey: true }, enter = key('Enter'), back = key('Backspace'), del = key('Delete');

// --- formats ---------------------------------------------------------------
is('<p>one [two] three</p>', cmd('bold'), '<p>one <b>[two]</b> three</p>');
is('<p>one <b>[two]</b> three</p>', cmd('bold'), '<p>one [two] three</p>');
is('<p>one <b>t[w]o</b> three</p>', cmd('bold'), '<p>one <b>t</b>[w]<b>o</b> three</p>');
is('<p>a[b<b>c</b>d]e</p>', cmd('bold'), '<p>a<b>[bcd]</b>e</p>');
is('<p>one [two <i>three</i>]</p>', key('b', prim), '<p>one <b>[two <i>three]</i></b></p>');
is('<p>a[b</p><p>c]d</p>', cmd('italic'), '<p>a<i>[b</i></p><p><i>c]</i>d</p>');
is('<h1>a [head] ing</h1>', cmd('bold'), '<h1>a <span style="font-weight: normal;">[head]</span> ing</h1>');
is('<p>[ab]</p>', all(cmd('underline'), cmd('strikeThrough')), '<p><s><u>[ab]</u></s></p>');
is('<p>x[2]</p>', all(cmd('superscript'), cmd('subscript')), '<p>x<sub>[2]</sub></p>');
is('<p>[red] and</p>', cmd('foreColor', '#f00'), '<p><span style="color: #f00;">[red]</span> and</p>');
is('<p>see [this]</p>', cmd('createLink', 'https://a.b/?c&d'), '<p>see <a href="https://a.b/?c&amp;d">[this]</a></p>');
is('<p>see <a href="x">[th]is</a></p>', cmd('unlink'), '<p>see [th]<a href="x">is</a></p>');
is('<p>[<b>a</b><i>b</i><a href="x">c</a>]</p>', cmd('removeFormat'), '<p>[ab<a href="x">c]</a></p>');
is('<p>ab|</p>', all(cmd('bold'), type('cd'), cmd('bold'), type('e')), '<p>ab<b>cd</b>e|</p>');
is('<p>[one] two</p>', all(cmd('bold'), cmd('undo')), '<p>[one] two</p>');

set('<p>one <b>t|wo</b></p>'); assert(document.queryCommandState('bold') && !document.queryCommandState('italic'), 'the state at a caret');
set('<p>o[ne <b>two</b>]</p>'); assert(!document.queryCommandState('bold'), 'and of a selection only partly bold');
set('<h2>a|b</h2>'); assert(document.queryCommandState('bold') && document.queryCommandValue('formatBlock') === 'h2', 'a heading is bold');
set('<p style="color: rgb(1, 2, 3)">a|b</p>'); assert(document.queryCommandValue('foreColor') === 'rgb(1, 2, 3)', document.queryCommandValue('foreColor'));

// --- Enter -----------------------------------------------------------------
is('<p>one| two</p>', enter, '<p>one</p><p>| two</p>');
is('<p class="x" id="i">one|</p>', enter, '<p class="x" id="i">one</p><p class="x">|<br></p>');
is('<p>|one</p>', enter, '<p><br></p><p>|one</p>');
is('<p>a <b>b|c</b> d</p>', enter, '<p>a <b>b</b></p><p><b>|c</b> d</p>');
is('<p>a <a href="x">bc|</a></p>', all(enter, type('d')), '<p>a <a href="x">bc</a></p><p>d|</p>');
is('<h1>head|</h1>', enter, '<h1>head</h1><div>|<br></div>');
is('<h1>he|ad</h1>', enter, '<h1>he</h1><h1>|ad</h1>');
is('<p>a[b</p><p>c]d</p>', enter, '<p>a</p><p>|d</p>');
is('ab|cd', enter, 'ab<div>|cd</div>');
is('|', all(type('a'), enter, type('b')), 'a<div>b|</div>');
is('<p>ab|</p>', all(key('Enter', { shiftKey: true }), type('c')), '<p>ab<br>c|</p>');
set('a|b'); ed.setAttribute('contenteditable', 'plaintext-only'); enter(); assert(ed.innerHTML === 'a<br>b' && !document.queryCommandEnabled('bold'), 'plaintext-only takes breaks and no formats: ' + ed.innerHTML);
is('<ul><li>a|</li></ul>', all(enter, type('b')), '<ul><li>a</li><li>b|</li></ul>');
is('<ul><li>a</li><li>|<br></li></ul>', enter, '<ul><li>a</li></ul><div>|<br></div>');
is('<ul><li>a</li><li>|<br></li><li>c</li></ul>', enter, '<ul><li>a</li></ul><div>|<br></div><ul><li>c</li></ul>');
is('<ul><li>a<ul><li>|<br></li></ul></li></ul>', enter, '<ul><li>a</li><li>|<br></li></ul>');
document.execCommand('defaultParagraphSeparator', false, 'p'); assert(document.queryCommandValue('defaultParagraphSeparator') === 'p', 'the separator is kept');
is('<h1>head|</h1>', enter, '<h1>head</h1><p>|<br></p>');

// A place between lines, which a selection set by script can be, is in the nearest one.
{
    const at = (html, q, o, act) => { set(html); sel.collapse(q ? ed.querySelector(q) : ed, o); act(); return get(); };
    let got = at("<ul>\n<li>a</li>\n<li>b</li>\n</ul>", "ul", 5, enter); assert(got === "<ul>\n<li>a</li>\n<li>b</li><li>|<br></li>\n</ul>", "after the last item: " + got);
    got = at("<p>ab</p>\n<p>cd</p>", "", 1, type("x")); assert(got === "<p>ab</p>\n<p>x|cd</p>", "between two paragraphs: " + got);
}

// --- lines that join, and lines that go ------------------------------------
is('<p>ab</p>\n<p>|cd</p>', back, '<p>ab|cd</p>\n');
is('<p>ab|</p>\n<p>cd</p>', del, '<p>ab|cd</p>\n');
is('<p>ab</p><p>|<br></p>', back, '<p>ab|</p>');
is('<p><br></p><h2>|cd</h2>', back, '<h2>|cd</h2>');
is('<p>a|</p>', back, '<p>|<br></p>');
is('<p>ab</p><hr><p>|cd</p>', back, '<p>ab</p><p>|cd</p>');
is('ab<div>|cd</div>', back, 'ab|cd');
is('<p>a[b</p><p>xx</p><p>c]d</p>', back, '<p>a|d</p>');
is('<h1>a[b</h1><ul><li>c]d</li><li>e</li></ul>', type('X'), '<h1>aX|d</h1><ul><li>e</li></ul>');
is('<ul><li>a</li><li>|b</li></ul>', back, '<ul><li>a|b</li></ul>');
is('<ul><li>|a</li><li>b</li></ul>', back, '<p>|a</p><ul><li>b</li></ul>');
is('<ul><li>a</li><li>|<br></li></ul>', back, '<ul><li>a</li></ul><p>|<br></p>');
is('\n<h1>[one</h1>\n<p>two]</p>\n', all(cmd('selectAll'), back, type('x')), '\n<h1>x|</h1>\n');
is('<table><tbody><tr><td>a</td><td>|b</td></tr></tbody></table>', back, '<table><tbody><tr><td>a</td><td>|b</td></tr></tbody></table>');

// --- lists and blocks -------------------------------------------------------
is('<p>a[b</p><p>c]d</p>', cmd('insertUnorderedList'), '<ul><li>a[b</li><li>c]d</li></ul>');
is('<ul><li>a[b</li><li>c]d</li></ul>', cmd('insertUnorderedList'), '<p>a[b</p><p>c]d</p>');
is('<ul><li>a|b</li></ul>', cmd('insertOrderedList'), '<ol><li>a|b</li></ol>');
is('<ul><li>a</li></ul><p>b|</p>', cmd('insertUnorderedList'), '<ul><li>a</li><li>b|</li></ul>');
is('<ul><li>a</li><li>b|</li></ul>', cmd('indent'), '<ul><li>a<ul><li>b|</li></ul></li></ul>');
is('<ul><li>a<ul><li>b|</li></ul></li></ul>', cmd('outdent'), '<ul><li>a</li><li>b|</li></ul>');
is('<p>a|b</p>', cmd('formatBlock', '<h2>'), '<h2>a|b</h2>');
is('a|b', cmd('formatBlock', 'blockquote'), '<blockquote>a|b</blockquote>');
is('<p>a|b</p>', cmd('justifyCenter'), '<p style="text-align: center;">a|b</p>'); assert(document.queryCommandState('justifyCenter'), 'and its state');
is('<p>a|b</p>', all(cmd('indent'), cmd('outdent')), '<p>a|b</p>');
is('<p>a|b</p>', cmd('insertHTML', '<i>x</i>y'), '<p>a<i>x</i>y|b</p>');
is('<p>a|b</p>', cmd('insertHorizontalRule'), '<p>a</p><hr><p>|b</p>');
is('<p>a|b</p>', cmd('insertText', 'one\ntwo'), '<p>aone</p><p>two|b</p>');

// --- undo -------------------------------------------------------------------
is('<p>ab|</p>', all(enter, type('cd'), cmd('undo')), '<p>ab</p><p>|<br></p>');
is('<p>ab|</p>', all(enter, type('cd'), cmd('undo'), cmd('undo')), '<p>ab|</p>');
is('<p>ab|</p>', all(enter, type('cd'), cmd('undo'), cmd('undo'), cmd('redo'), cmd('redo')), '<p>ab</p><p>cd|</p>');
is('<p>ab</p><p>|cd</p>', all(back, key('z', prim)), '<p>ab</p><p>|cd</p>');

// The page hears of each edit once, at the host, though the caret's own block went.
{
    set('<p>ab</p><p>|cd</p>'); const heard = []; for (const t of ['beforeinput', 'input']) ed.addEventListener(t, e => heard.push(`${t} ${e.inputType} ${e.target.id}`));
    back(); enter(); cmd('bold')(); sel.selectAllChildren(ed); cmd('bold')();
    assert(heard.join() === ['deleteContentBackward', 'insertParagraph', 'formatBold'].flatMap(t => [`beforeinput ${t} ed`, `input ${t} ed`]).join(), heard.join());
}

// --- the caret's ways --------------------------------------------------------
const word = mac ? { altKey: true } : { ctrlKey: true }, go = (d, g, n = 1) => () => { while (n--) sel.modify('move', d, g); };
is('<p>ab|<b>cd</b></p>', key('ArrowRight'), '<p>ab<b>c|d</b></p>');
is('<p>ab|</p>\n<p>cd</p>', key('ArrowRight'), '<p>ab</p>\n<p>|cd</p>');
is('<p>ab</p><p><br></p><p>|cd</p>', key('ArrowLeft'), '<p>ab</p><p>|<br></p><p>cd</p>');
is('<p>[ab]c</p>', key('ArrowLeft'), '<p>|abc</p>');
is('<p>ab |cd<b>ef</b> gh</p>', key('ArrowRight', { ...word, shiftKey: true }), mac ? '<p>ab [cd<b>ef]</b> gh</p>' : '<p>ab [cd<b>ef</b> ]gh</p>');
is('<p>one two|</p>', key('ArrowLeft', word), '<p>one |two</p>');
is("<p>|don't été</p>", go('forward', 'word', 2), mac ? "<p>don't été|</p>" : "<p>don't été|</p>");
is('<p>abc</p><p><br></p><p>ab|c</p>', all(key('ArrowUp'), key('ArrowUp')), '<p>ab|c</p><p><br></p><p>abc</p>');
is('<p>ab|c</p><p>abc</p>', key('ArrowDown'), '<p>abc</p><p>ab|c</p>');
is('<p>a<b>b|c</b>d</p>', key('Home'), '<p>|a<b>bc</b>d</p>');
is('<p>a<b>b|c</b>d</p>', go('forward', 'lineboundary'), '<p>a<b>bc</b>d|</p>');
is('<p>ab</p><p>c|d</p>', go('backward', 'documentboundary'), '<p>|ab</p><p>cd</p>');

// Two clicks take a word, three its paragraph, one a line with nothing on it.
{
    const press = (r, n) => { while (n--) click(r.x, r.y); flush(); };
    const mid = (n, a, b) => { const r = document.createRange(); r.setStart(n, a); r.setEnd(n, b); const q = r.getBoundingClientRect(); return { x: q.left + q.width / 2, y: q.top + q.height / 2 }; };
    set('<p>|one d<b>éj</b>à two</p><p><br></p><p>x</p>'); const b = ed.querySelector('b').firstChild;
    press(mid(b, 0, 1), 2); assert(sel.toString() === 'déjà', 'the word, over its elements: ' + sel); advanceTime(1000);
    press(mid(b, 0, 1), 3); assert(sel.toString() === 'one déjà two', 'the paragraph: ' + sel); advanceTime(1000);
    const r = ed.children[1].getBoundingClientRect(); press({ x: r.left + 30, y: r.top + r.height / 2 }, 1); type('new')(); assert(ed.children[1].innerHTML === 'new', 'an empty line is clicked into: ' + ed.innerHTML);
}
console.log('rich editing ok');
