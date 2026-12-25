// An attribute in a namespace is not the engine's attribute of that name
// (dom/namespaced_attributes.h): styles, selectors and markup, which
// web-platform-tests do not look at together. And a Range's boundary on an
// Attr, and a processing instruction's attributes.

const NS = 'urn:test';
const el = document.createElement('div');
el.setAttribute('style', 'width: 40px');
el.setAttributeNS(NS, 't:style', 'width: 90px');
el.setAttributeNS(NS, 'class', 'spaced');
document.body.appendChild(el);

assert(el.getBoundingClientRect().width === 40, 'the inline style is the one without a namespace');
assert(el.className === '' && !el.matches('.spaced'), 'nor is it the class');
assert(el.outerHTML.endsWith(' t:style="width: 90px" class="spaced"></div>'), 'markup: ' + el.outerHTML);

const copy = el.cloneNode();
assert(copy.getAttributeNS(NS, 'style') === 'width: 90px' && copy.isEqualNode(el), 'a clone has it');
copy.removeAttributeNS(NS, 'style');
assert(copy.style.width === '40px' && !copy.isEqualNode(el), 'removing it leaves the inline style');

const xml = new XMLSerializer().serializeToString(el);
const back = new DOMParser().parseFromString(xml, 'text/xml').documentElement;
assert(back.getAttributeNS(NS, 'style') === 'width: 90px' && back.getAttributeNS(NS, 'class') === 'spaced',
       'its namespace survives XML: ' + xml);

const attr = el.getAttributeNodeNS(NS, 'class');
const range = document.createRange();
range.selectNodeContents(attr);
assert(range.startContainer === attr && range.commonAncestorContainer === attr && range.collapsed, 'a range on an Attr');
el.removeAttributeNS(NS, 'class');
assert(range.startContainer === attr && attr.ownerElement === null && attr.value === 'spaced', 'the Attr outlives its element\'s attribute');

const pi = document.createProcessingInstruction('t', 'a = "1"  b=\'&lt;\'');
assert(pi.getAttribute('b') === '<' && pi.getAttributeNames().join() === 'a,b', 'attributes of a processing instruction');
pi.setAttribute('a', '"');
assert(pi.data === 'a="&quot;" b="&lt;"', 'written back: ' + pi.data);

console.log('test_attribute_namespaces: OK');
