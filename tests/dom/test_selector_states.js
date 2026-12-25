// State selectors, @scope and nesting, style and scroll-state queries, and the
// functions a value can be computed with.
const is = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);
const $ = (id) => document.getElementById(id);
const show = (css, html) => { document.body.innerHTML = `<style>*{margin:0;padding:0} ${css}</style>${html}`; flush(); };
const px = (id, p) => parseFloat(getComputedStyle($(id))[p]);
const near = (got, want, what, by = 0.05) => assert(Math.abs(got - want) <= by, `${what}: ${got}, not ${want}`);

show('', `<form><input id=n type=number min=2 max=5 value=9><input id=r type=radio name=g><input id=c type=checkbox checked>
<button id=b1>go</button><button id=b2>go</button></form><input id=ph placeholder=x><p id=rtl dir=rtl>x<b id=in>y</b></p>
<p id=auto dir=auto>\u05d0\u05d1</p><p id=de lang=de-AT>x</p><details id=d open><summary>s</summary></details>`);
const on = (id, sel) => $(id).matches(sel);
assert(on('n', ':out-of-range') && !on('n', ':in-range'), 'out of range');
$('n').value = 3;
assert(on('n', ':in-range') && !on('n', ':out-of-range'), 'in range');
assert(on('r', ':indeterminate'), 'a group with none chosen');
assert(on('c', ':default') && on('b1', ':default') && !on('b2', ':default'), ':default');
assert(on('ph', ':placeholder-shown') && !on('n', ':placeholder-shown'), ':placeholder-shown');
assert(on('rtl', ':dir(rtl)') && on('in', ':dir(rtl)') && on('auto', ':dir(rtl)') && on('de', ':dir(ltr)'), ':dir()');
assert(on('de', ':lang(fr, de)') && on('de', ':lang("*-AT")') && !on('de', ':lang(fr)'), ':lang() lists');
assert(on('d', ':open') && !on('d', ':modal') && !on('ph', ':autofill'), ':open');

show(`@scope (.card) to (.slot) { p { width: 11px } } .n { width: 12px; & > i { display:block; width: 13px } .x & { height: 14px } }
  #q { container-type: inline-size; width: 200px; --theme: dark } @container style(--theme: dark) { #k { width: 15px } }`,
`<div class=card><p id=s1>x</p><div class=slot><p id=s2>x</p></div></div><div class=x><div id=n1 class=n><i id=n2></i></div></div><div id=q><p id=k>x</p></div>`);
is([px('s1', 'width'), px('s2', 'width') === 11], '11,false', '@scope and its limit');
is([px('n1', 'width'), px('n2', 'width'), px('n1', 'height')], '12,13,14', 'nesting');
is(px('k', 'width'), 15, 'a style query');

show(`#m{width:calc(1px * sin(30deg) * 100);height:calc(1px * pow(2, 5));margin-left:round(up, 13px, 5px);margin-top:mod(17px, 5px);margin-right:rem(-17px, 5px);padding-top:calc(1px * sqrt(49));padding-left:calc(10px * sign(-3px) + 30px)}
  #g{width:calc(100px * progress(5, 0, 10));height:attr(data-h px, 1px);--on:1;padding-left:if(style(--on: 1): 7px; else: 9px)}
  li{list-style:none;width:calc(sibling-index() * 10px);height:calc(sibling-count() * 1px)}
  @function --twice(--v <length>) returns <length> { result: calc(var(--v) * 2) } #f{width:--twice(21px)}`,
`<p id=m>x</p><p id=g data-h=23>x</p><ul><li><li id=li><li></ul><p id=f>x</p>`);
near(px('m', 'width'), 50, 'sin()');
is(['height', 'marginLeft', 'marginTop', 'marginRight', 'paddingTop', 'paddingLeft'].map((p) => px('m', p)), '32,15,2,-2,7,20', 'pow, round, mod, rem, sqrt, sign');
is([px('g', 'width'), px('g', 'height'), px('g', 'paddingLeft')], '50,23,7', 'progress, attr, if');
is([px('li', 'width'), px('li', 'height')], '20,3', 'sibling-index, sibling-count');
is(px('f', 'width'), 42, '@function');

// A registered property blends by its syntax, and what reads it follows; the
// children that inherit it too.
show(`@property --w { syntax: '<length>'; inherits: true; initial-value: 0px } #t{width:var(--w);--w:100px;transition:--w 1s linear} #t.on{--w:200px} #t i{display:block;width:var(--w)}`, '<div id=t><i id=u></i></div>');
advanceTime(16); $('t').className = 'on'; flush(); advanceTime(500);
near(px('t', 'width'), 150, 'halfway', 5);
near(px('u', 'width'), px('t', 'width'), 'and the child', 0.5);
advanceTime(600); is(px('t', 'width'), 200, 'there');
CSS.registerProperty({ name: '--reg', syntax: '<number>', inherits: false, initialValue: '4' });
show('#z{width:calc(var(--reg) * 5px)}', '<p id=z>x</p>');
is(px('z', 'width'), 20, 'registered by script');
const refused = (def) => { try { CSS.registerProperty(def); return 'taken'; } catch (e) { return e.name; } };
is([refused({ name: '--reg', syntax: '*', inherits: false }), refused({ name: '--bad', syntax: '<number>', inherits: false, initialValue: 'red' }), refused({ name: '--no' })],
    'InvalidModificationError,SyntaxError,TypeError', 'and refused');

show(`#sc{container-type:scroll-state;height:100px;overflow:auto} @container scroll-state(scrollable: bottom) { #sq { width: 31px } } #sq{height:300px}`, '<div id=sc><div id=sq></div></div>');
advanceTime(16);
is(px('sq', 'width'), 31, 'more below');
$('sc').scrollTop = 200; advanceTime(16); advanceTime(16);
assert(px('sq', 'width') !== 31, 'the end');
console.log('selector states ok');
