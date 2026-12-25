// Where an event handler attribute's names are looked for: the element, its
// form owner, the document, then the globals. A <body>'s handler of its window
// has the globals alone.

const root = document.getElementById('root');
let got = [];
globalThis.scopeNote = (...what) => got.push(...what);

function run(el, text) {
    got = [];
    el.setAttribute('onclick', text);
    el.dispatchEvent(new Event('click', { cancelable: true }));
    return got.join();
}

root.innerHTML = '<form id="scope-form" name="theForm" action="/go"><input id="in" name="field" value="typed"></form>' +
    '<input id="outside" form="scope-form" value="far"><div id="plain"></div>';
const form = document.getElementById('scope-form');
const input = document.getElementById('in');
const outside = document.getElementById('outside');
const plain = document.getElementById('plain');

// The element comes first, then the form, then the document.
assert(run(input, 'scopeNote(value, name, method, readyState, this === event.target)') ===
       'typed,field,get,' + document.readyState + ',true', got.join());
assert(run(outside, 'scopeNote(value, method)') === 'far,get', 'the form attribute names the owner: ' + got.join());
assert(run(plain, 'scopeNote(typeof method, typeof createElement, typeof Array)') === 'undefined,function,function',
       'no form, no form members: ' + got.join());

// A method is called on the object that has it.
form.submit = function () { got.push('submitted', this === form); };
assert(run(input, 'submit()') === 'submitted,true', got.join());
assert(run(plain, 'scopeNote(createElement("b").tagName)') === 'B', got.join());

// A name is stored to where it was found.
run(input, 'value = "written"');
assert(input.value === 'written' && !('value' in globalThis), 'value is the input\'s: ' + input.value);

// The parameter and the text's own names hide them all.
assert(run(input, 'var value = 1; scopeNote(value, event.type)') === '1,click' && input.value === 'written', got.join());

// What DOM marks unscopable is the page's.
const hadRemove = Object.getOwnPropertyDescriptor(globalThis, 'remove');
globalThis.remove = () => got.push('page');
assert(run(plain, 'remove()') === 'page' && plain.isConnected, got.join());
if (hadRemove) Object.defineProperty(globalThis, 'remove', hadRemove);
else delete globalThis.remove;
assert(Element.prototype[Symbol.unscopables].replaceWith === true, 'Element has its unscopables');
assert(document[Symbol.unscopables].append === true, 'and a document');
assert(Object.getPrototypeOf(Element.prototype[Symbol.unscopables]) === null, 'on no prototype');

// Named for the attribute.
assert(plain.onclick.name === 'onclick' && plain.onclick.length === 1, plain.onclick.name);

// `onclick` in the text is the element's, not the function's own name.
run(plain, 'onclick = null');
assert(plain.onclick === null, 'the handler took itself off');
assert(run(plain, 'scopeNote(typeof onclick)') === 'function' && plain.onclick.name === 'onclick', got.join());

// One text on many elements is compiled once, and each has its own function.
{
    const table = document.createElement('div');
    table.innerHTML = '<button onclick="scopeNote(value, this.value === value)"></button>'.repeat(1000);
    root.appendChild(table);
    const before = __host.handlerTexts();
    got = [];
    let i = 0;
    for (const b of table.children) {
        b.value = 'row' + i++;
        b.dispatchEvent(new Event('click'));
    }
    assert(got.length === 2000 && got[0] === 'row0' && got[1998] === 'row999' && got[1999] === true,
           'each row read its own value: ' + got.slice(-2));
    assert(__host.handlerTexts() === before + 1, 'compiled once: ' + (__host.handlerTexts() - before));
    assert(table.children[0].onclick !== table.children[1].onclick, 'a function each');
    table.remove();
}

// A text that closes the function and goes on is a SyntaxError, and none of it
// runs, wherever it stops.
for (const text of ['}; scopeNote("escaped"); {', '}} scopeNote("escaped"); {{', '}}}} scopeNote("escaped"); {{{{',
                    '} function onclick() { scopeNote("escaped")']) {
    const old = window.onerror;
    let errors = 0;
    window.onerror = () => { ++errors; return true; };
    assert(run(plain, text) === '' && errors === 1, text + ': ' + errors + ' ' + got.join());
    assert(plain.onclick === null, text + ' made a handler');
    window.onerror = old;
}
{
    const old = window.onerror;
    let errors = 0;
    window.onerror = () => { ++errors; return true; };
    assert(run(plain, '} scopeNote("escaped"); {') === '' && errors === 1, 'reported once: ' + errors + ' ' + got.join());
    assert(plain.onclick === null, 'and there is no handler');
    window.onerror = old;
}

// The window's handler on <body>.
got = [];
document.body.setAttribute('onresize', 'scopeNote(typeof tagName, typeof createElement, this === window)');
window.dispatchEvent(new Event('resize'));
assert(got.join() === 'undefined,undefined,true', got.join());
document.body.removeAttribute('onresize');

root.innerHTML = '';
delete globalThis.scopeNote;
