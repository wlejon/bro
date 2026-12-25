// setHTML, Document.parseHTML, Sanitizer, and the sanitizer option of the Unsafe methods.
const box = document.createElement('div');
document.body.append(box);
const set = (html, options) => { box.setHTML(html, options); return box.innerHTML; };
const same = (got, want, what) => assert(got === want, `${what}: ${got}`);
globalThis.ran = 0;

same(set('<b class=x title=t onclick="ran++">b</b><!--c--><script>ran++<\/script><img src=x onerror="ran++">'), '<b title="t">b</b>', 'the default');
same(set('<a href=" java\nscript:ran++">a</a><a href="/x">x</a>'), '<a>a</a><a href="/x">x</a>', 'script links');
same(set('<p>a<iframe></iframe><svg><use href="#a"></use><circle r="2"></circle></svg></p>'), '<p>a<svg><circle r="2"></circle></svg></p>', 'nested');
const all = { sanitizer: { removeElements: ['i'] } };
same(set('<i>i</i><em onclick="ran++" id=e data-a=1>e</em><script>ran++<\/script><!--c-->', all), '<em id="e" data-a="1">e</em>', 'never what runs');
same(set('<p><b>b</b> <u class=k>u</u></p>', { sanitizer: { elements: ['b', { name: 'u', attributes: ['class'] }], replaceWithChildrenElements: ['p'] } }),
    '<b>b</b> <u class="k">u</u>', 'a list, and children kept');

const s = new Sanitizer();
assert(s.allowElement({ name: 'img', attributes: ['alt'] }) && s.allowAttribute('class') && !s.allowAttribute('class') && s.removeElement('b'), 'changes');
same(set('<img alt=a src=x><b>b</b><i class=c>i</i>', { sanitizer: s }), '<img alt="a"><i class="c">i</i>', 'a Sanitizer');
assert(s.get().elements.some((e) => e.name === 'img') && !s.get().elements.some((e) => e.name === 'b'), 'get()');
let error = null;
try { new Sanitizer({ elements: ['a'], removeElements: ['b'] }); } catch (e) { error = e; }
assert(error instanceof TypeError, 'a contradiction');

box.setHTMLUnsafe('<b onclick="ran++">b</b><i>i</i>', all); same(box.innerHTML, '<b onclick="ran++">b</b>', 'the unsafe one does as told');
box.setHTMLUnsafe('<i>i</i>'); same(box.innerHTML, '<i>i</i>', 'and alone, nothing');
const root = document.createElement('div').attachShadow({ mode: 'open' });
root.setHTML('<b>b</b><script>1<\/script>'); same(root.innerHTML, '<b>b</b>', 'a shadow root');
const doc = Document.parseHTML('<title>t</title><p onclick="ran++">p</p><script>ran++<\/script>');
assert(doc instanceof Document && doc.title === 't' && doc.querySelector('p').attributes.length === 0 && !doc.querySelector('script'), 'parseHTML');
same(Document.parseHTMLUnsafe('<i>i</i><b>b</b>', all).body.innerHTML, '<b>b</b>', 'parseHTMLUnsafe');
assert(ran === 0, 'nothing ran');
console.log('sanitizer ok');
