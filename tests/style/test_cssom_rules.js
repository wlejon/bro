// The CSSRule family: nested rules, the at-rules' own classes, what is left
// out or refused, and the texts they are written back as.

const eq = (got, want, what) => assert(got === want, `${what}: ${JSON.stringify(got)}, not ${JSON.stringify(want)}`);
const threw = (fn) => { try { fn(); } catch (e) { return e.name; } return ''; };

const style = document.createElement('style');
document.head.appendChild(style);
assert(style.sheet instanceof CSSStyleSheet && style.sheet.cssRules.length === 0, 'an empty <style> has a sheet');
const box = document.createElement('div');
box.className = 'a';
box.innerHTML = '<p class="b">x</p>';
document.body.append(box);
const p = box.firstChild;

// Nesting.
const sheet = style.sheet;
sheet.insertRule('.a { color: red; }');
const outer = sheet.cssRules[0];
eq(outer.cssText, '.a { color: red; }', 'a style rule');
outer.insertRule('.b { color: green; }');
eq(outer.cssRules[0].selectorText, '& .b', 'a nested selector says what it is relative to');
eq(outer.cssText, '.a {\n  color: red;\n  & .b { color: green; }\n}', 'with a rule in it');
eq(getComputedStyle(p).color, 'rgb(0, 128, 0)', 'and it applies');
outer.insertRule('z-index: 3;', 1);
assert(outer.cssRules[1] instanceof CSSNestedDeclarations, 'declarations alone are a rule');
eq(outer.cssRules[1].cssText, 'z-index: 3;', 'their text');
outer.selectorText = '.none';
eq(getComputedStyle(p).color, 'rgb(0, 0, 0)', 'the outer selector moves the nested ones');
const taken = outer.cssRules[0];
outer.deleteRule(0);
assert(taken.parentRule === null && taken.parentStyleSheet === null, 'a deleted rule belongs to nothing');

// Every member is the prototype's.
eq(JSON.stringify([outer, sheet, outer.style, sheet.cssRules]), '[{},{},{},{}]', 'nothing of its own to write out');

// Refusals.
eq(threw(() => outer.insertRule('& .c {}', 9)), 'IndexSizeError', 'past the end');
eq(threw(() => sheet.insertRule('a {} b {}')), 'SyntaxError', 'two rules');
eq(threw(() => sheet.insertRule('a:nonsense {}')), 'SyntaxError', 'no selector');
eq(threw(() => sheet.insertRule('@import "x.css";', 1)), 'HierarchyRequestError', '@import after a style rule');
eq(threw(() => sheet.insertRule('@namespace "http://a";')), 'InvalidStateError', '@namespace beside a style rule');
eq(threw(() => sheet.insertRule()), 'TypeError', 'no argument');

// New text, new sheet; the edits are gone.
style.textContent = '@layer base, page;\n@media  Screen AND (min-width:1px) { .a { margin: 0 } }\n' +
    '@container card (width > 10px) { .a { top: 0 } }\n@scope (.a) to (.b) { p { top: 0 } }\n@layer base { }\n' +
    '@property --len { syntax: "<length>"; inherits: false; initial-value: 0px }\n@page named:First { size: A4 landscape }\n' +
    '@counter-style dots { system: cyclic; symbols: "*"; }\n@unknown { a { top: 0 } }\n' +
    '@keyframes "none" { from { top: 0 } 50%, to { top: 1px } 120% { top: 2px } }';
assert(style.sheet !== sheet && sheet.ownerNode === null, 'the old sheet is no longer the element\'s');
const r = style.sheet.cssRules;
eq(Array.from(r, (x) => x.constructor.name).join(), ['CSSLayerStatementRule', 'CSSMediaRule', 'CSSContainerRule', 'CSSScopeRule',
    'CSSLayerBlockRule', 'CSSPropertyRule', 'CSSPageRule', 'CSSCounterStyleRule', 'CSSKeyframesRule'].join(), 'the classes');
eq(r[0].nameList.join(), 'base,page', 'nameList');
eq(r[1].media.mediaText, 'screen and (min-width: 1px)', 'mediaText');
eq(r[1].media[0], r[1].media.item(0), 'media by index');
r[1].media.appendMedium('print');
r[1].media.appendMedium('PRINT');
eq(r[1].conditionText, 'screen and (min-width: 1px), print', 'appendMedium, once');
eq(threw(() => r[1].media.deleteMedium('tv')), 'NotFoundError', 'deleteMedium');
eq(`${r[2].containerName}|${r[2].containerQuery}`, 'card|(width > 10px)', 'the container');
eq(`${r[3].start}|${r[3].end}`, '.a|.b', 'the scope');
eq(r[4].cssText, '@layer base {\n}', 'an empty layer');
eq(`${r[5].name}|${r[5].syntax}|${r[5].inherits}|${r[5].initialValue}`, '--len|<length>|false|0px', 'the property');
eq(r[6].cssText, '@page named:first { size: a4 landscape; }', 'the page');
eq(r[7].system, 'cyclic', 'the counter style');
eq(r[8].name, 'none', 'keyframes named by a string');
eq(Array.from(r[8].cssRules, (k) => k.keyText).join('; '), '0%; 50%, 100%', 'keyText, and none past 100%');
eq(r[8][1], r[8].cssRules[1], 'keyframes by index');
eq(threw(() => { r[8][0].keyText = 'middle'; }), 'SyntaxError', 'a bad keyText');

// Declarations.
style.textContent = ".q { COLOR : red ; nonsense: 1; background-image: url( 'x.png' ); color: blue !important }";
const s = style.sheet.cssRules[0].style;
eq(s.cssText, 'background-image: url("x.png"); color: blue !important;', 'what a block keeps');
eq(s.getPropertyPriority('color'), 'important', 'its priority');
s.setProperty('width', 'purple');
eq(s.width, '', 'a value the property cannot take is not set');
s.setProperty('margin', '1px 2px');
eq(s.marginLeft, '2px', 'a longhand of a shorthand');

// The sheet was edited; its text node's own change still gives a new one.
const edited = style.sheet;
style.firstChild.data = '.a { color: rgb(7, 8, 9); }';
assert(style.sheet !== edited, 'new text in the same node, new sheet');
eq(style.sheet.cssRules[0].cssText, '.a { color: rgb(7, 8, 9); }', 'of that text');
eq(getComputedStyle(box).color, 'rgb(7, 8, 9)', 'which applies');

style.remove();
box.remove();
console.log('test_cssom_rules: OK');
