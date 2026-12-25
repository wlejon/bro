// CloseWatcher, Escape among watchers, dialogs and popovers, and <dialog closedby>.
document.body.innerHTML = `<style>body { margin: 0 } dialog { position: fixed; margin: 0; left: 100px; top: 100px; width: 200px; height: 100px; padding: 0 }</style>
<div id=pop popover>pop</div><dialog id=d closedby=any><b id=in>in</b></dialog><dialog id=n closedby=none>n</dialog>`;
flush();
const $ = (id) => document.getElementById(id), heard = [];
const escape = () => { keyDown('Escape'); keyUp('Escape'); advanceTime(20); flush(); };
const watch = (name, options) => {
    const w = new CloseWatcher(options);
    w.oncancel = () => heard.push(name + ' cancel');
    w.onclose = () => heard.push(name + ' close');
    return w;
};

watch('a');
const b = watch('b');
b.addEventListener('cancel', (e) => e.preventDefault(), { once: true });
escape(); assert(heard.join() === 'b cancel', 'the newest, which stays: ' + heard);
escape(); assert(heard.join() === 'b cancel,b cancel,b close', 'and goes: ' + heard);
$('pop').showPopover(); heard.length = 0;
escape(); assert(!$('pop').matches(':popover-open') && !heard.length, 'a popover shown after it is first');
$('pop').showPopover();
const c = watch('c');
escape(); assert($('pop').matches(':popover-open') && heard.join() === 'c cancel,c close', 'one made after the popover: ' + heard);
$('pop').hidePopover(); heard.length = 0;
const stop = new AbortController();
watch('gone', { signal: stop.signal }); stop.abort();
c.requestClose(); c.close();
escape(); escape(); assert(heard.join() === 'a cancel,a close', 'one aborted or closed hears nothing: ' + heard);

const d = $('d'), n = $('n');
const open = (how) => { d[how](); flush(); };
assert(d.closedBy === 'any', 'reflected');
open('show'); escape(); assert(!d.open, 'Escape closes a dialog that is not modal');
for (const how of ['show', 'showModal']) {
    open(how);
    click(150, 150); flush(); assert(d.open, how + ': a press inside');
    click(400, 300); flush(); assert(!d.open, how + ': a press outside');
}
d.addEventListener('cancel', (e) => e.preventDefault(), { once: true });
open('showModal'); click(400, 300); flush(); assert(d.open, 'cancelled');
d.setAttribute('closedby', 'closerequest'); click(400, 300); flush(); assert(d.open, 'not by a press');
escape(); assert(!d.open, 'by Escape');
n.showModal(); escape(); assert(n.open, 'none: not by Escape');
n.close();
d.removeAttribute('closedby'); open('show'); escape(); assert(d.open, 'without it, one that is not modal stays');
console.log('close watcher ok');
