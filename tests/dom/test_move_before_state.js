// moveBefore keeps what insertBefore resets: a frame's document, animations and transitions, the focus,
// scroll offsets, an open popover and dialog.
document.body.innerHTML = `<style>@keyframes go { to { opacity: 0 } } #r { animation: go 10s linear }
    #t { display: block; width: 100px; transition: width 10s linear } #s { height: 50px; overflow: auto } #s p { height: 500px }
    div:focus-within { outline: 3px solid red }</style>
<div id=a><iframe id=f srcdoc="<p id=p>p</p>"></iframe><b id=r>r</b><b id=t>t</b><div id=s><p>tall</p></div>
<span id=i><input id=field value=typed></span><div id=o popover>o</div><dialog id=d>d <button id=in>in</button></dialog></div><div id=z></div>`;
flush();
const $ = (id) => document.getElementById(id), f = $('f'), z = $('z'), field = $('field');
assert(waitUntil(() => f.contentDocument && f.contentDocument.getElementById('p')), 'the frame loads');
const inner = f.contentDocument, heard = [];
inner.getElementById('p').textContent = 'changed';
for (const type of ['blur', 'focus', 'toggle', 'close', 'transitioncancel', 'animationcancel', 'animationstart'])
    document.addEventListener(type, (e) => heard.push(type), true);
$('t').style.width = '200px';
$('s').scrollTop = 120;
flush(); advanceTime(5000);
$('o').showPopover();
field.focus(); field.setSelectionRange(1, 3);
advanceTime(20); heard.length = 0;
const opacity = () => Number(getComputedStyle($('r')).opacity), width = () => $('t').offsetWidth;
const wasOpacity = opacity(), wasWidth = width();
assert(wasOpacity > 0.2 && wasOpacity < 0.8 && wasWidth > 120 && wasWidth < 180, `under way: ${wasOpacity} ${wasWidth}`);

for (const id of ['f', 'r', 't', 's', 'i', 'o']) z.moveBefore($(id), null);
flush(); advanceTime(100);
assert(f.contentDocument === inner && inner.getElementById('p').textContent === 'changed', 'the frame\'s document');
assert(opacity() < wasOpacity && opacity() > wasOpacity - 0.1, 'the animation goes on: ' + opacity());
assert(width() >= wasWidth && width() < wasWidth + 10, 'and the transition: ' + width());
assert($('s').scrollTop === 120, 'the scroll offset: ' + $('s').scrollTop);
assert(document.activeElement === field && field.selectionStart === 1 && field.selectionEnd === 3, 'the focus and the selection');
assert(getComputedStyle(z).outlineStyle === 'solid' && getComputedStyle($('a')).outlineStyle !== 'solid', ':focus-within is where it is');
assert($('o').matches(':popover-open'), 'the popover');
assert(heard.length === 0, 'and nothing is heard of it: ' + heard);

$('d').showModal(); flush();
z.moveBefore($('d'), z.firstChild); flush();
assert($('d').open && $('d').matches(':modal') && document.activeElement === $('in'), 'a modal dialog');
$('d').close();
console.log('move before state ok');
