// popover=hint, and interestfor: what is shown while the pointer rests on a button.
document.body.innerHTML = `<style>body { margin: 0 } button { position: absolute; left: 0; width: 100px; height: 30px }
    [popover] { inset: auto; margin: 0; left: 200px; width: 100px; height: 40px; padding: 0; border: 0 }</style>
<button id=b interestfor=tip style="top: 0; interest-delay: 100ms 300ms">b</button>
<div id=auto popover style="top: 100px">auto</div><div id=h1 popover=hint style="top: 200px">1</div>
<div id=h2 popover=hint style="top: 250px">2</div><div id=tip popover=hint style="top: 0">tip</div>`;
flush();
const $ = (id) => document.getElementById(id), open = (id) => $(id).matches(':popover-open');
$('auto').showPopover(); $('h1').showPopover();
assert(open('auto') && open('h1') && $('h1').popover === 'hint', 'a hint leaves an auto one');
$('h2').showPopover(); assert(open('auto') && !open('h1') && open('h2'), 'but no other hint');
$('auto').hidePopover(); $('auto').showPopover(); assert(!open('h2'), 'an auto one closes hints');
$('auto').hidePopover();

const b = $('b'), tip = $('tip'), heard = [];
for (const type of ['interest', 'loseinterest']) {
    tip.addEventListener(type, (e) => heard.push(type + (e instanceof InterestEvent && e.source === b && e.isTrusted)));
}
assert(b.interestForElement === tip, 'interestForElement');
const style = getComputedStyle(b);
assert(parseFloat(style.interestDelayStart) > 0 && style.interestDelayEnd !== 'normal', 'interest-delay: ' + style.interestDelayStart);
mouseMove(50, 15); advanceTime(50); assert(!open('tip'), 'not at once');
advanceTime(100); assert(open('tip') && heard.join() === 'interesttrue', 'after the delay: ' + heard);
flush(); mouseMove(250, 20); advanceTime(600); assert(open('tip'), 'kept from in it');
mouseMove(400, 300); advanceTime(150); assert(open('tip'), 'not lost at once');
advanceTime(300); assert(!open('tip') && heard.length === 2 && heard[1] === 'loseinteresttrue', 'lost: ' + heard);

tip.addEventListener('interest', (e) => e.preventDefault(), { once: true });
mouseMove(50, 15); advanceTime(150); advanceTime(300);
assert(!open('tip') && heard.length === 3, 'prevented, and not asked again: ' + heard);
mouseMove(400, 300); advanceTime(50); mouseMove(50, 15); advanceTime(150);
assert(open('tip'), 'until the next time');
console.log('popover hint ok');
