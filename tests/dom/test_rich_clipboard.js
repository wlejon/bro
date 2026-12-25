// Rich text through the clipboard: a copy or cut in a page leaves text/html
// beside text/plain, and a paste into an editing host puts it in, with what
// runs, loads or takes input left out.
//
// Documents are written with the selection in them, [ ] or a caret |, and read
// back the same way.
const root = document.getElementById('root'), sel = getSelection();
let ed;

function set(html, attrs = 'contenteditable="true"') {
    root.innerHTML = `<div id="ed" ${attrs} style="width:400px;font:16px Arial"></div>`;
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
const mac = navigator.platform.startsWith('Mac'), prim = mac ? { metaKey: true } : { ctrlKey: true };
const key = (k, m = prim) => { keyDown(k, m); keyUp(k, m); flush(); };
async function clip(type) {
    const [item] = await navigator.clipboard.read();
    return item?.types.includes(type) ? await (await item.getType(type)).text() : null;
}
const offer = (html, text) => navigator.clipboard.write([new ClipboardItem({ ...(text && { 'text/plain': text }), 'text/html': html })]);

// --- copy --------------------------------------------------------------------
async function copies(html, want, plain, attrs) {
    await navigator.clipboard.writeText('');
    set(html, attrs); key('c');
    const got = await clip('text/html'), text = await clip('text/plain');
    assert(got === want, `${html}\n   copies as ${got}\n   not       ${want}`);
    if (plain !== undefined) assert(text === plain, `${html} copies as the text ${JSON.stringify(text)}`);
}
await copies('<p>one [<b>two</b> three]</p>', '<b>two</b> three', 'two three');
await copies('<p>one <b><i>t[w]o</i></b></p>', '<b><i>w</i></b>', 'w');
await copies('<p>a[b</p><p>c]d</p>', '<p>b</p><p>c</p>');
await copies('<h2>[head]</h2>', '<h2>head</h2>', 'head');
await copies('<h2>[he]ad</h2>', 'he');
await copies('<ul><li>[a</li><li>b]</li></ul>', '<ul><li>a</li><li>b</li></ul>');
await copies('<p>[a &lt; b]</p>', 'a &lt; b', 'a < b');
await copies('<p>[just read]</p>', 'just read', 'just read', '');
await copies('<p>x[y<script>1</script>z]</p>', 'yz');
{
    set('<p>see [<a href="other.html">this</a>]</p>'); key('c');
    const link = (await clip('text/html')).match(/^<a href="(.*)">this<\/a>$/);
    assert(link && link[1] === new URL('other.html', document.baseURI).href, 'a copied link has its full address: ' + link?.[1]);
}

// What a listener set takes the place of both.
set('<p>[ab]</p>');
ed.addEventListener('copy', e => { e.clipboardData.setData('text/plain', 'mine'); e.preventDefault(); });
key('c');
assert(await clip('text/plain') === 'mine' && await clip('text/html') === null, "a listener's copy is all there is");

// --- paste ---------------------------------------------------------------------
async function pastes(before, html, after, text = 'plain') {
    await offer(html, text); set(before); key('v');
    const got = get();
    assert(got === after, `${html} into ${before}\n   gives ${got}\n   not   ${after}`);
}
await pastes('<p>a|d</p>', 'b<b>c</b>', '<p>ab<b>c</b>|d</p>');
await pastes('<p>a[xx]d</p>', '<i>b</i>', '<p>a<i>b</i>|d</p>');
await pastes('<p>a<b>[xx]</b>d</p>', '<i>b</i>', '<p>a<i>b</i>|d</p>');
await pastes('<p>a|d</p>', '<p>b</p><p>c</p>', '<p>ab</p><p>c|d</p>');
await pastes('<p>a|d</p>', '<h1>b</h1>', '<p>ab|d</p>');
await pastes('<p>|<br></p>', '<h1>b</h1>', '<h1>b|</h1>');
await pastes('<p>a|d</p>', '<p>b</p><ul><li>c</li></ul>', '<p>ab</p><ul><li>c|</li></ul><p>d</p>');
await pastes('<ul><li>a|</li><li>d</li></ul>', '<ul><li>b</li><li>c</li></ul>', '<ul><li>ab</li><li>c|</li><li>d</li></ul>');
await pastes('<ul><li>a|</li></ul>', '<p>b</p><p>c</p>', '<ul><li>ab</li><li>c|</li></ul>');
await pastes('<ul><li>|<br></li></ul>', '<p>b</p><p>c</p>', '<ul><li>b</li><li>c|</li></ul>');
await pastes('a|d', '<p>b</p><p>c</p>', 'ab<p>c|d</p>');
await pastes('a|d', '<p>b</p>', 'ab|d');
await pastes('|', '<p>b</p><p>c</p>', '<p>b</p><p>c|</p>');
await pastes('<pre>a|d</pre>', '<p>b</p>', '<pre>aplain|d</pre>');
await pastes('<p>a|</p>', '<table><tbody><tr><td>b</td></tr></tbody></table>', '<p>a</p><table><tbody><tr><td>b|</td></tr></tbody></table>');
// As other programs write it.
await pastes('<p>|<br></p>', '<meta charset="utf-8"><b style="font-weight:normal;" id="docs-internal-guid-1"><p dir="ltr">b</p>\n<p dir="ltr">c</p></b><br class="Apple-interchange-newline">',
    '<p dir="ltr">b</p><p dir="ltr">c|</p>');
await pastes('<p>|<br></p>', '<p class=MsoNormal>b <o:p></o:p></p>\r\n\r\n<p class=MsoNormal>c<o:p></o:p></p>',
    '<p class="MsoNormal">b </p><p class="MsoNormal">c|</p>');
await pastes('<p>|<br></p>', '<li>b</li><li>c</li>', '<ul><li>b</li><li>c|</li></ul>');

// Only text and its looks come in.
await pastes('<p>a|</p>', '<img src="nothing.invalid" onerror="globalThis.ran = 1"><script>globalThis.ran = 1</script>b', '<p>a<img src="nothing.invalid">b|</p>');
await pastes('<p>a|</p>', '<a href=" java\tscript:ran()" onclick="ran()">b</a>', '<p>a<a>b</a>|</p>');
await pastes('<p>a|</p>', '<a href="https://a.b/?c&amp;d">b</a>', '<p>a<a href="https://a.b/?c&amp;d">b</a>|</p>');
await pastes('<p>a|</p>', '<a href="data:text/html,x">b</a>', '<p>a<a>b</a>|</p>');
await pastes('<p>a|</p>', '<iframe srcdoc="x">y</iframe><style>*{color:red}</style><form action="x"><input value="1"><button>b</button></form>', '<p>ab|</p>');
await pastes('<p>a|</p>', '<svg><script>1</script><a>y</a></svg><math><mi>z</mi></math>b', '<p>ab|</p>');
await pastes('<p>a|</p>', '<span style="color: red; position: fixed; background: url(x); background-color: blue; font-family: \'a;b\'">b</span>',
    '<p>a<span style="color: red; background-color: blue; font-family: \'a;b\';">b</span>|</p>');
await pastes('<p>a|</p>', '<span contenteditable="true">b</span><!-- c -->', '<p>a<span>b</span>|</p>');
await pastes('<p>a|</p>', '<x-thing><b>b</b></x-thing>', '<p>a<b>b</b>|</p>');
await new Promise(r => setTimeout(r, 0)); advanceTime(20); flush();
assert(globalThis.ran === undefined, 'nothing pasted has run');
{
    const deep = '<b>'.repeat(5000) + 'x'; await offer(deep, 'x'); set('<p>|<br></p>'); key('v');
    assert(ed.querySelectorAll('b').length < 1000, 'and nothing goes on without end');
}

// Shift, a plaintext-only host and a field take the text.
await offer('<b>rich</b>', 'text');
set('<p>a|</p>'); key('v', { ...prim, shiftKey: true }); assert(get() === '<p>atext|</p>', 'with Shift: ' + ed.innerHTML);
set('a|', 'contenteditable="plaintext-only"'); key('v'); assert(ed.innerHTML === 'atext', 'plaintext-only: ' + ed.innerHTML);
root.innerHTML = '<input id="f">'; document.getElementById('f').focus(); key('v'); assert(document.getElementById('f').value === 'text', 'a field');

// What the page is told.
{
    const seen = [];
    set('<p>a|</p>');
    ed.addEventListener('paste', e => seen.push(e.type, e.clipboardData.types.join(), e.clipboardData.getData('text/html'), [...e.clipboardData.items].map(i => i.type).join()));
    ed.addEventListener('beforeinput', e => { if (e.dataTransfer) seen.push(e.inputType, e.dataTransfer.getData('text/html'), e.dataTransfer.getData('text/plain')); });
    key('v');
    assert(seen.join(' ') === 'paste text/plain,text/html <b>rich</b> text/plain,text/html insertFromPaste <b>rich</b> text', seen.join(' '));
    assert(ed.innerHTML === '<p>a<b>rich</b></p>', ed.innerHTML);
    key('z'); assert(ed.innerHTML === '<p>a</p>', 'a paste is one step to undo: ' + ed.innerHTML);
}

// Cut and pasted back, and the same by execCommand.
set('<p>a[b<b>c</b></p><p>d]e</p>'); key('x'); assert(get() === '<p>a|e</p>', 'cut: ' + ed.innerHTML);
set('<p>a|e</p>'); key('v'); assert(get() === '<p>ab<b>c</b></p><p>d|e</p>', 'and put back: ' + ed.innerHTML);
set('<p>a[<b>b</b>]c</p>'); document.execCommand('copy'); set('<p>x|</p>');
assert(document.execCommand('paste') && get() === '<p>x<b>b</b>|</p>', 'execCommand: ' + ed.innerHTML);

root.innerHTML = '';
