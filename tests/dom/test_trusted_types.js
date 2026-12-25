// trustedTypes and the sinks (host_trusted_types.cpp): first a page that asks for nothing, then
// one that does (test_app/trusted_child).
const threw = (f) => { try { f(); return ''; } catch (e) { return e.name; } };
const p = trustedTypes.createPolicy('clean', { createHTML: (s, extra) => s.replace(/</g, '&lt;') + (extra || ''), createScriptURL: (s) => s });
const html = p.createHTML('<b>', '!');
assert(html instanceof TrustedHTML && String(html) === '&lt;b>!' && trustedTypes.isHTML(html) && !trustedTypes.isHTML('x'), 'made: ' + html);
assert(threw(() => p.createScript('1')) === 'TypeError' && threw(() => new TrustedHTML()) === 'TypeError', 'no rule, no constructor');
const d = document.createElement('div');
d.innerHTML = html; assert(d.textContent === '<b>!', 'a sink takes it: ' + d.textContent);
d.innerHTML = '<i>x</i>'; assert(d.firstChild.tagName === 'I', 'and a string');
assert(trustedTypes.getAttributeType('script', 'src') === 'TrustedScriptURL' && trustedTypes.getAttributeType('div', 'onclick') === 'TrustedScript', 'attribute types');
assert(trustedTypes.getPropertyType('div', 'innerHTML') === 'TrustedHTML' && trustedTypes.getPropertyType('div', 'id') === null, 'property types');

const frame = document.createElement('iframe');
frame.src = 'trusted_child';
document.body.append(frame);
flush();
assert(waitUntil(() => frame.contentWindow && frame.contentWindow.__out !== undefined), 'the frame ran');
const got = frame.contentWindow.__out;
assert(got === 'TypeError,TypeError,TypeError,TypeError,TypeError,TypeError,y,TypeError,,TrustedHTML Element innerHTML', got);
const refused = frame.contentWindow.__refused;
assert(waitUntil(() => refused.length === 7), 'each refusal is an event: ' + refused.length);
assert(refused[0] === 'require-trusted-types-for Element innerHTML|<b>x</b>' && refused[5] === 'trusted-types other', refused.join());
frame.remove();
console.log('trusted types ok');
