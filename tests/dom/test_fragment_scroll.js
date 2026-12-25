// A link to a fragment of the page brings the element it names to the top of
// the view and makes it :target; an element of a shadow tree is never it.

document.body.innerHTML =
    '<style>:target { outline-width: 7px; outline-style: solid; }</style>' +
    '<div style="height: 3000px"><a id="go" href="#">go</a></div><div id="host"></div>' +
    '<p id="by-id">id</p><div style="height: 500px"></div><p><a name="by-name">name</a></p>' +
    '<p id="a b">decoded</p><div style="height: 3000px"></div>';
document.getElementById('host').attachShadow({ mode: 'open' }).innerHTML = '<p id="hidden">in a shadow tree</p>';
flush();

const link = document.getElementById('go');
function follow(fragment) {
    link.setAttribute('href', fragment);
    link.click();
    flush();
    return window.scrollY;
}
const topOf = (el) => el.getBoundingClientRect().top;
const byId = document.getElementById('by-id');

assert(follow('#by-id') > 0 && Math.abs(topOf(byId)) < 1, 'the element with the id is at the top: ' + topOf(byId));
assert(byId.matches(':target') && document.querySelector(':target') === byId, 'and is :target');
assert(getComputedStyle(byId).outlineWidth === '7px', 'styled as it');

const named = document.querySelector('a[name]');
follow('#by-name');
assert(Math.abs(topOf(named)) < 1, 'an anchor by its name: ' + topOf(named));
assert(!byId.matches(':target') && getComputedStyle(byId).outlineWidth !== '7px', 'the last is :target no more');

follow('#a%20b');
assert(document.querySelector(':target') === document.getElementById('a b'), 'the fragment is percent-decoded');

const before = window.scrollY;
assert(follow('#hidden') === before, 'nothing in a shadow tree is scrolled to');
assert(document.querySelector(':target') === null, 'nor is it :target');

assert(follow('#') === 0, 'an empty fragment is the top of the page');
follow('#by-id');
assert(follow('#top') === 0, 'so is #top');
location.hash = 'by-id';
flush();
assert(Math.abs(topOf(byId)) < 1, 'location.hash scrolls too');

byId.remove();
flush();
assert(document.querySelector(':target') === null, 'a removed element is out of the page');
console.log('test_fragment_scroll: OK');
