// What a live list does beside listing (host_list_proxy.cpp): its indices and
// names are read-only, a script's own properties stay, and one list object
// serves an element for good, a select's options and classList among them.

document.body.innerHTML =
    '<ul id="list"><li id="one">1</li><li name="two">2</li></ul>' +
    '<select id="pick"><option>a</option><option>b</option></select><p id="p" class="x y"></p>';

function refused(fn) {
    'use strict';
    try { fn(); } catch (e) { return e instanceof TypeError; }
    return false;
}

const kids = document.getElementById('list').children;
assert(kids.length === 2 && kids.one === kids[0] && kids.two === kids[1], 'items by index and by name');
assert(Object.getOwnPropertyNames(kids).join() === '0,1,one,two', 'own names: ' + Object.getOwnPropertyNames(kids));
assert(refused(() => { 'use strict'; kids[0] = 1; }), 'an index is read-only');
assert(refused(() => { 'use strict'; delete kids.one; }), 'a name cannot be deleted');
kids.mine = 7;
assert(kids.mine === 7 && document.getElementById('list').children.mine === 7, 'a property of the script\'s own stays');

const pick = document.getElementById('pick');
pick.options[2] = new Option('c');
assert(pick.options.length === 3 && pick.options[2].text === 'c', 'select.options takes an option by index');

const p = document.getElementById('p');
p.classList.add();
p.classList.remove();
assert(p.className === 'x y', 'add() and remove() of nothing change nothing: ' + p.className);
assert(p.classList[1] === 'y' && p.classList[2] === undefined && 1 in p.classList && !(2 in p.classList), 'classList by index');

console.log('test_list_proxies: OK');
