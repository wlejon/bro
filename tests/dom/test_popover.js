// Popovers (src/bronze_host/host_popover.cpp), command buttons, checkVisibility.
document.body.innerHTML = `<style>body{margin:0} button{position:absolute;left:0;width:100px;height:30px} [popover]{width:200px;height:100px;box-sizing:border-box;margin:auto} dialog{margin:auto} dialog button{position:static}</style>
<button id=b popovertarget=p style="top:0">open</button><button id=c command=show-modal commandfor=d style="top:40px">dialog</button>
<div id=clip style="overflow:hidden;height:0"><div id=p popover>one <button id=b2 popovertarget=q style="top:60px">more</button></div></div>
<div id=q popover style="top:300px;bottom:auto">two</div><div id=m popover=manual style="top:500px;bottom:auto">three</div><dialog id=d><button id=x command=close commandfor=d value=done>x</button></dialog>`;
flush();
const $ = (id) => document.getElementById(id);
const open = (id) => $(id).matches(':popover-open');
const log = [];
for (const id of ['p', 'q', 'm']) for (const t of ['beforetoggle', 'toggle']) $(id).addEventListener(t, (e) => log.push(`${id} ${t} ${e.oldState}>${e.newState}`));
const press = (id) => { const r = $(id).getBoundingClientRect(); click(r.left + r.width / 2, r.top + r.height / 2); advanceTime(16); };

assert(!$('p').checkVisibility() && $('b').checkVisibility(), 'closed: not rendered');
assert($('p').popover === 'auto' && $('m').popover === 'manual' && $('b').popover === null, 'the property');
press('b');
assert(open('p') && $('p').checkVisibility(), 'its button opens it');
const r = $('p').getBoundingClientRect();
assert(Math.abs(r.left + r.width / 2 - innerWidth / 2) < 1 && r.height === 100, `in the middle, out of its clip: ${JSON.stringify(r)}`);
assert(document.elementFromPoint(r.left + 150, r.top + 20) === $('p'), 'on top');
assert(log.join() === 'p beforetoggle closed>open,p toggle closed>open', log.join());

// One inside the other stays; a press outside closes both, the inner first.
press('b2');
assert(open('p') && open('q'), 'the one it was opened from stays');
$('m').showPopover();
log.length = 0;
click(innerWidth - 5, innerHeight - 5); advanceTime(16);
assert(!open('p') && !open('q') && open('m'), 'a press outside closes the auto ones');
assert(log[0] === 'q beforetoggle open>closed' && log[1] === 'p beforetoggle open>closed', log.join());
$('m').hidePopover();

// Its own button closes it again; Escape too, and focus goes back.
press('b'); press('b');
assert(!open('p'), 'the button closes it');
$('b').focus();
$('p').showPopover(); $('b2').focus();
keyDown('Escape'); keyUp('Escape'); advanceTime(16);
assert(!open('p') && document.activeElement === $('b'), 'Escape, and focus is back: ' + (document.activeElement || {}).id);

// Another auto one closes it; opening can be prevented; what is no popover throws.
$('p').showPopover(); $('q').showPopover();
assert(!open('p') && open('q'), 'one at a time');
$('q').hidePopover();
$('p').addEventListener('beforetoggle', (e) => e.preventDefault(), { once: true });
assert($('p').togglePopover() === false && $('p').togglePopover() === true && $('p').togglePopover(true) === true && $('p').togglePopover(false) === false, 'toggle, prevented once');
let name = ''; try { $('b').showPopover(); } catch (e) { name = e.name; }
assert(name === 'NotSupportedError', name);

press('c');
assert($('d').open && $('d').matches(':modal'), 'command=show-modal');
press('x');
assert(!$('d').open, 'command=close');
