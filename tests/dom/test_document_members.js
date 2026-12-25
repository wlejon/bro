// document.body, head, title, dir, the colours, lastModified and the collections.

const threw = (fn) => { try { fn(); } catch (e) { return e.name; } return null; };
const page = (title) => document.implementation.createHTMLDocument(title);
const SVG = 'http://www.w3.org/2000/svg';

// ---- body, from the tree as it is ------------------------------------------------
const doc = page('t');
const first = doc.body;
const next = doc.createElement('body');
doc.body = next;
assert(doc.body === next && first.parentNode === null, 'a new body takes the place of the old');
const frames = doc.createElement('frameset');
doc.body = frames;
assert(doc.body === frames && next.parentNode === null, 'and a frameset of it');
frames.remove();
assert(doc.body === null, 'none left');
doc.documentElement.appendChild(doc.createElement('x')).appendChild(doc.createElement('body'));
assert(doc.body === null, 'only a child of the root');
assert(threw(() => { doc.body = 'text'; }) === 'TypeError', 'not a string');
assert(threw(() => { doc.body = doc.createElement('div'); }) === 'HierarchyRequestError', 'not a div');
assert(threw(() => { doc.body = null; }) === 'HierarchyRequestError', 'not null');
doc.documentElement.remove();
assert(threw(() => { doc.body = next; }) === 'HierarchyRequestError', 'not without a root');
assert(document.head.localName === 'head' && document.head.parentNode === document.documentElement, 'head');

// ---- title ---------------------------------------------------------------------------
assert(page(' a\t\tb\n c ').title === 'a b c', 'its white space collapsed');
const none = page();
assert(none.title === '' && !none.querySelector('title'), 'no title');
none.title = 'made';
assert(none.head.lastChild.localName === 'title' && none.title === 'made', 'set where there was none');
none.head.remove();
none.title = 'lost';
assert(none.title === '', 'nowhere to put it');

const svg = document.implementation.createDocument(SVG, 'svg', null);
svg.documentElement.appendChild(svg.createElementNS(SVG, 'g')).appendChild(svg.createElementNS(SVG, 'title')).textContent = 'inner';
assert(svg.title === '', "an SVG document's is its root's own");
svg.title = 'drawing';
assert(svg.title === 'drawing' && svg.documentElement.firstChild.namespaceURI === SVG, 'made first in the root');
const xml = document.implementation.createDocument(null, 'foo', null);
xml.title = 'no';
assert(xml.title === '' && xml.documentElement.childNodes.length === 0, 'an XML document takes none');

// ---- dir and the colours -----------------------------------------------------------------
const plain = page('p');
plain.dir = 'RTL';
assert(plain.dir === 'rtl' && plain.documentElement.getAttribute('dir') === 'RTL', 'dir is the root element\'s');
plain.dir = 'sideways';
assert(plain.dir === '', 'a word it does not know reads as none');
plain.bgColor = 'red';
plain.fgColor = null;
assert(plain.body.getAttribute('bgcolor') === 'red' && plain.bgColor === 'red', 'bgColor');
assert(plain.body.getAttribute('text') === '' && plain.linkColor === '', 'null is empty');

// ---- lastModified --------------------------------------------------------------------------
assert(/^\d\d\/\d\d\/\d{4} \d\d:\d\d:\d\d$/.test(document.lastModified), 'lastModified: ' + document.lastModified);

// ---- collections ----------------------------------------------------------------------------
for (const name of ['children', 'forms', 'images', 'embeds', 'scripts', 'links', 'anchors', 'applets'])
    assert(document[name] === document[name] && document[name] instanceof HTMLCollection, name + ' is one object');
assert(document.embeds === document.plugins, 'plugins is embeds');
const forms = document.forms;
const had = forms.length;
const form = document.body.appendChild(document.createElement('form'));
assert(forms.length === had + 1 && forms[had] === form, 'which is live');
form.remove();
assert(document.applets.length === 0, 'there are no applets');

// ---- by class and by name ---------------------------------------------------------------------
const box = document.body.appendChild(document.createElement('div'));
box.innerHTML = '<p class=undefined name=undefined></p><p class=null name=null></p><p></p>';
box.appendChild(document.createElementNS(SVG, 'g')).setAttribute('name', 'null');
for (const root of [document, box]) {
    assert(root.getElementsByClassName(undefined).length === 1, 'undefined is a word');
    assert(root.getElementsByClassName(null).length === 1, 'null is a word');
    assert(root.getElementsByClassName('').length === 0, 'no class is no element');
}
assert(document.getElementsByName(undefined).length === 1, 'the name "undefined"');
assert(document.getElementsByName(null).length === 1, 'the name "null", of an HTML element');

console.log('document members OK');
