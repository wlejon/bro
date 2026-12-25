// Controls in a disabled fieldset match :disabled and are styled so, but for those in its first legend.
document.head.insertAdjacentHTML('beforeend', '<style>#dfs input:disabled { width: 77px } #dfs input:enabled { width: 33px }</style>');
document.body.insertAdjacentHTML('beforeend',
    '<fieldset id="dfs"><legend><input id="l"></legend><div><input id="i"><p id="p">text</p></div></fieldset>');
const [f, l, i, p] = ['dfs', 'l', 'i', 'p'].map((id) => document.getElementById(id));
const width = (e) => getComputedStyle(e).width;
flush();
assert(!i.matches(':disabled') && width(i) === '33px', 'enabled: ' + width(i));
f.disabled = true;
flush();
assert(i.matches(':disabled') && !l.matches(':disabled') && !p.matches(':disabled'), 'what is disabled');
assert(width(i) === '77px' && width(l) === '33px', 'styled: ' + width(i) + ', ' + width(l));
f.disabled = false;
flush();
assert(width(i) === '33px', 'enabled again: ' + width(i));
f.remove();
console.log('PASS: a disabled fieldset');
