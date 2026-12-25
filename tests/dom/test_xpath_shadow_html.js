// XPath 1.0 through document.evaluate, and declarative shadow roots through
// setHTMLUnsafe, getHTML and Document.parseHTMLUnsafe.
const root = document.getElementById('root') || document.body;
root.innerHTML =
    '<ul id="list" class="a b"><li n="1">one</li><li n="2">two <b>bold</b></li><li n="3">three</li></ul>' +
    '<!--note--><p id="last" lang="en-GB">  some   text </p>';
const list = document.getElementById('list');

const value = (expr, node = list) => {
    const r = document.evaluate(expr, node, null, XPathResult.ANY_TYPE, null);
    if (r.resultType === XPathResult.NUMBER_TYPE) return r.numberValue;
    if (r.resultType === XPathResult.STRING_TYPE) return r.stringValue;
    if (r.resultType === XPathResult.BOOLEAN_TYPE) return r.booleanValue;
    const out = [];
    for (let n = r.iterateNext(); n; n = r.iterateNext()) out.push(n.nodeType === 1 ? n.getAttribute('n') || n.localName : n.nodeValue);
    return out.join(',');
};
const cases = [
    ['li', '1,2,3'],
    ['LI[2]', '2'],
    ['li[last()]', '3'],
    ['li[position() mod 2 = 1]', '1,3'],
    ['.//b/ancestor::li', '2'],
    ['li[3]/preceding-sibling::li[1]', '2'],
    ['li[3]/preceding-sibling::*', '1,2'],
    ['li[b]/following::li', '3'],
    ['li[2]/@n', '2'],
    ['li/@n/..', '1,2,3'],
    ['//ul[@id="list"]/li[contains(., "o")]', '1,2'],
    ['id("last")/@id', 'last'],
    ['li[@n=3] | li[@n=1]', '1,3'],
    ['following-sibling::comment()', 'note'],
    ['li[1]/text()', 'one'],
    ['count(li)', 3],
    ['sum(li/@n) * 2 - 1', 11],
    ['7 mod -4 + -6 div 4', 1.5],
    ['1 div 0', Infinity],
    ['round(-2.5)', -2],
    ['string(1000000000000000000000)', '1000000000000000000000'],
    ['string(0.0000001)', '0.0000001'],
    ['normalize-space(id("last"))', 'some text'],
    ['substring("12345", 1.5, 2.6)', '234'],
    ['substring("12345", 0 div 0, 3)', ''],
    ['substring-before("1999/04", "/")', '1999'],
    ['substring-after("1999/04", "/")', '04'],
    ['translate("--aaa--", "abc-", "ABC")', 'AAA'],
    ['concat(name(), ":", local-name(li[1]))', 'ul:li'],
    ['string-length("abc")', 3],
    ['li = "one"', true],
    ['li != "one"', true],
    ['li/@n > 2 and not(li/@n > 3)', true],
    ['boolean(li[4])', false],
    ['id("last")[lang("en")]/@id', 'last'],
];
for (const [expr, want] of cases) {
    const got = value(expr);
    assert(got === want, expr + ' gave ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
}

const snap = document.evaluate('//li', document, null, XPathResult.ORDERED_NODE_SNAPSHOT_TYPE, null);
assert(snap.snapshotLength === 3 && snap.snapshotItem(1).textContent === 'two bold' && snap.snapshotItem(3) === null, 'a snapshot');
assert(document.evaluate('/html', list, null, 9, null).singleNodeValue === document.documentElement, 'from the root');
assert(document.evaluate('/', list, null, 9, null).singleNodeValue === document, 'the document is the root');

const nameOfThrow = (fn) => { try { fn(); return 'nothing'; } catch (e) { return e.name; } };
assert(nameOfThrow(() => document.evaluate('li[', list, null, 0, null)) === 'SyntaxError', 'a bad expression');
assert(nameOfThrow(() => document.evaluate('q:li', list, null, 0, null)) === 'NamespaceError', 'an unknown prefix');
assert(nameOfThrow(() => document.evaluate('1 + 1', list, null, 7, null)) === 'TypeError', 'no node-set');
const iterator = document.evaluate('li', list, null, XPathResult.ORDERED_NODE_ITERATOR_TYPE, null);
assert(iterator.iterateNext() !== null && !iterator.invalidIteratorState, 'iterating');
list.setAttribute('class', 'c');
assert(iterator.invalidIteratorState && nameOfThrow(() => iterator.iterateNext()) === 'InvalidStateError', 'a changed document');

const xml = new DOMParser().parseFromString('<a xmlns="urn:x"><b k="1"/><B/></a>', 'application/xml');
const compiled = new XPathEvaluator().createExpression('count(//x:b)', (p) => (p === 'x' ? 'urn:x' : null));
assert(compiled instanceof XPathExpression && compiled.evaluate(xml, 1).numberValue === 1, 'a prefix in XML');

// ---- declarative shadow roots
const host = document.createElement('div');
root.appendChild(host);
const markup = '<section><template shadowrootmode="open" shadowrootserializable=""><p>in <slot></slot></p></template>light</section>';
host.setHTMLUnsafe(markup);
const section = host.firstChild;
assert(section.shadowRoot && section.shadowRoot.serializable && section.shadowRoot.querySelector('slot'), 'setHTMLUnsafe makes the root');
assert(section.textContent === 'light' && !section.querySelector('template'), 'and leaves no template');
assert(host.getHTML() === '<section>light</section>', 'getHTML alone: ' + host.getHTML());
assert(host.getHTML({ serializableShadowRoots: true }) === markup, 'with shadow roots: ' + host.getHTML({ serializableShadowRoots: true }));
host.innerHTML = markup;
assert(!host.firstChild.shadowRoot && host.firstChild.querySelector('template'), 'innerHTML makes none');

const closed = host.attachShadow({ mode: 'closed' });
closed.setHTMLUnsafe('<i>x</i>');
assert(host.getHTML({ shadowRoots: [closed] }).startsWith('<template shadowrootmode="closed"><i>x</i></template>'), 'a named closed root');

const doc = Document.parseHTMLUnsafe('<body>' + markup + '</body>');
assert(doc instanceof Document && doc.querySelector('section').shadowRoot, 'parseHTMLUnsafe');

console.log('test_xpath_shadow_html: done');
