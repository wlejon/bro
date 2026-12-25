// Controls as pages style and drive them: appearance, old property names,
// :invalid and :user-invalid, radios by arrow key, what Tab stops at.
const $ = (s) => document.querySelector(s), is = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);
const S = (css, html) => { document.body.innerHTML = `<style>body{margin:0;background:#fff} ${css}</style>${html}`; flush(); };
const css = (s, p) => getComputedStyle($(s))[p], press = (k, o) => { keyDown(k, o); keyUp(k, o); flush(); };

S('input{padding:8px 10px;border:3px solid red;background:#123;width:100%} .c input{width:auto} #n{appearance:none;width:20px;height:20px;background:rgb(0,200,0)} #w{-webkit-appearance:none}',
  '<label class=c><input type=checkbox id=k></label><input type=checkbox id=n checked><input id=t><select id=w><option>a</select><div id=d></div>');
is([css('#k', 'width'), css('#k', 'paddingLeft'), css('#k', 'borderTopWidth')], '13px,0px,0px', 'a checkbox keeps its own box');
is([css('#t', 'paddingLeft'), css('#t', 'borderTopWidth')], '10px,3px', 'a text field takes the page\'s');
is([css('#n', 'borderTopWidth'), css('#n', 'appearance'), css('#w', 'appearance'), css('#k', 'appearance'), css('#d', 'appearance')], '3px,none,none,auto,none', 'appearance');

S('#a{display:flex;grid-gap:7px 9px;-webkit-user-select:none;word-wrap:break-word;-webkit-filter:blur(2px);-webkit-transform:scale(2)}', '<div id=a></div>');
is([css('#a', 'rowGap'), css('#a', 'columnGap'), css('#a', 'userSelect'), css('#a', 'overflowWrap'), css('#a', 'filter'), css('#a', 'transform')],
    '7px,9px,none,break-word,blur(2px),matrix(2, 0, 0, 2, 0, 0)', 'old names');
assert(CSS.supports('grid-gap', '3px') && CSS.supports('-webkit-user-select', 'none') && CSS.supports('appearance', 'none') && !CSS.supports('-webkit-nonsense', '1'), 'supports');

S('input:invalid{color:rgb(1,1,1)} input:valid{color:rgb(2,2,2)} input:user-invalid{color:rgb(3,3,3)} form:invalid{opacity:.5} label:has(:invalid){opacity:.25} input:out-of-range{color:rgb(4,4,4)}',
  '<form id=f><label id=l><input id=i required></label><input id=o type=number max=5 value=3><input id=p pattern="[a-z]+" value=abc><button id=s>s</button></form>');
const looks = () => ['#i', '#o', '#p'].map((s) => css(s, 'color').match(/\d/)[0]).join('') + ' ' + css('#f', 'opacity') + ' ' + css('#l', 'opacity');
is(looks(), '122 0.5 0.25', 'invalid from the start, not by the user\'s doing');
$('#s').click(); is(looks(), '322 0.5 0.25', 'after a try to submit');
$('#i').value = 'x'; is(looks(), '222 1 1', 'made valid'); $('#o').value = '9'; is(looks(), '242 0.5 1', 'out of range');
$('#o').value = '1'; $('#p').value = 'A1'; is(looks(), '223 0.5 1', 'a pattern'); $('#p').value = 'a';
$('#i').setCustomValidity('no'); assert($('#i').matches(':invalid') && $('#f').matches(':invalid'), 'a custom error'); $('#i').setCustomValidity('');
$('#i').value = ''; $('#f').reset(); is(looks(), '122 0.5 0.25', 'reset');
const late = document.createElement('input'); late.required = true; $('#f').append(late); assert(late.matches(':invalid'), 'one just added');

S('', '<form><input type=radio name=q value=a checked><input type=radio name=q value=b disabled><input type=radio name=q value=c><input type=radio name=z value=other></form>');
const log = []; document.querySelector('form').addEventListener('change', (e) => log.push(e.target.value));
$('[value=a]').focus(); press('ArrowRight'); is([$(':checked').value, document.activeElement.value], 'c,c', 'the next enabled radio');
press('ArrowDown'); is($(':checked').value, 'a', 'round the end'); press('ArrowUp'); is($(':checked').value, 'c', 'and back'); is(log, 'c,a,c', 'each a change');
addEventListener('keydown', (e) => e.preventDefault(), { once: true }); press('ArrowUp'); is($(':checked').value, 'c', 'unless prevented');

S('#far{margin-top:3000px}', `<a id=a>no</a><a id=b href=x>link</a><div id=c tabindex=0>div</div><div id=d tabindex=-1>no</div><button id=e disabled>no</button><button id=f style="display:none">no</button><button id=g style="visibility:hidden">no</button>
  <div inert><button id=h>no</button></div><details><summary id=i>s</summary><button id=j>no</button></details><input type=radio name=r id=k><input type=radio name=r id=l checked><p id=m contenteditable>e</p><input id=n tabindex=2><input id=o tabindex=1><button id=far>far</button>`);
const seen = []; for (let i = 0; i < 9; i++) { press('Tab'); seen.push(document.activeElement.id); }
is(seen, 'o,n,b,c,i,l,m,far,o', 'Tab\'s order'); press('Tab', { shiftKey: true }); is(document.activeElement.id, 'far', 'and back');
assert($('#far').getBoundingClientRect().bottom <= innerHeight, 'what it goes to is in view');
$('#d').focus(); press('Tab'); is(document.activeElement.id, 'i', 'from something no stop itself');

// A field filled and focused as it is made owes no change until something is typed.
for (const tag of ['input', 'textarea']) {
    S('', '<button id=x>x</button>');
    const field = document.createElement(tag), told = []; field.value = 'as it was'; field.addEventListener('change', () => told.push(field.value));
    document.body.append(field); field.focus(); field.select(); $('#x').focus(); is(told, '', tag + ' left as it was');
    field.focus(); field.select(); textInput('new'); $('#x').focus(); is(told, 'new', tag + ' typed in');
}
console.log('form controls ok');
