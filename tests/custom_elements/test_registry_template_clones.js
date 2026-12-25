// The copy of an element a <template> holds is still no window's: it has no
// registry and is not made custom until it is put in a tree of the page or
// adopted.

let made = 0;
class CloneProbe extends HTMLElement {
    constructor() { super(); made++; }
}
customElements.define('clone-probe', CloneProbe);

const template = document.createElement('template');
template.innerHTML = '<clone-probe><b></b></clone-probe>';
const source = template.content.firstElementChild;
assert(source.customElementRegistry === null, 'what the template holds has none');

const copy = source.cloneNode(true);
assert(copy.customElementRegistry === null, 'nor has its copy');
assert(copy.firstElementChild.customElementRegistry === null, 'nor what is in the copy');
assert(made === 0, 'which is not constructed');
assert(copy.cloneNode(true).customElementRegistry === null && made === 0, 'nor a copy of the copy');

document.body.appendChild(copy);
assert(copy.customElementRegistry === customElements && made === 1, 'in the page it has the page\'s, and is made');
assert(copy instanceof CloneProbe, 'as its class');
copy.remove();
assert(copy.customElementRegistry === customElements, 'and keeps it when taken out');

const adopted = document.adoptNode(source.cloneNode(true));
assert(adopted.customElementRegistry === customElements, 'adoptNode gives it the document\'s');

const imported = document.importNode(source, true);
assert(imported.customElementRegistry === customElements && imported instanceof CloneProbe, 'as importNode does');

// A copy of a document has the document's scoped registry.
const scoped = new CustomElementRegistry();
const inert = document.implementation.createHTMLDocument();
assert(inert.cloneNode(true).customElementRegistry === null, 'a document without a registry copies without');
scoped.initialize(inert);
const twin = inert.cloneNode(true);
assert(twin.customElementRegistry === scoped, 'one with a scoped registry copies with it');
assert(twin.documentElement.customElementRegistry === scoped, 'and its elements keep theirs');
console.log('test_registry_template_clones: OK');
