// An element's title shows as a tooltip by the pointer once it has rested
// there half a second (engine/title_tooltip.h): not before, gone on a press
// and not back over the same element, back after moving to another. An empty
// title on a nearer element hides its ancestor's. The tooltip is a dark box
// below and right of the pointer, so it is probed as pixels on a white page.

const root = document.getElementById('root');
document.body.style.background = '#fff';
root.innerHTML =
    '<div id="a" title="First tip" style="position:absolute;left:20px;top:20px;width:120px;height:40px;background:#fff"></div>' +
    '<div id="b" title="Second tip&#10;on two lines" style="position:absolute;left:20px;top:200px;width:120px;height:40px;background:#fff">' +
    '<span id="quiet" title="" style="display:inline-block;width:30px;height:30px"></span></div>';
flush();

// The tooltip's box starts 12 px right of and 20 px below the pointer; its padding is dark.
function tipAt(px, py) {
    const p = getPixel(px + 16, py + 23);
    return p.r < 80 && p.g < 80 && p.b < 80;
}

mouseMove(60, 40);
advanceTime(200);
assert(!tipAt(60, 40), 'no tooltip before the pointer has rested half a second');
advanceTime(400);
assert(tipAt(60, 40), 'the title shows after half a second over the element');

mouseDown(60, 40, 0);
mouseUp(60, 40, 0);
advanceTime(50);
assert(!tipAt(60, 40), 'a press hides it');
advanceTime(800);
assert(!tipAt(60, 40), 'and it stays hidden over the same element');

// A press held for some frames, on an element the pointer has only just come to.
mouseMove(300, 400);
advanceTime(50);
mouseMove(60, 40);
mouseDown(60, 40, 0);
advanceTime(100);
mouseUp(60, 40, 0);
advanceTime(800);
assert(!tipAt(60, 40), 'a press right on arriving, and held, keeps it hidden too');

mouseMove(100, 230);
advanceTime(600);
assert(tipAt(100, 230), 'another element\'s title shows after its own wait');

mouseMove(300, 400);
advanceTime(50);
assert(!tipAt(100, 230), 'leaving the element takes it away');

// The span's empty title hides its parent's.
mouseMove(35, 215);
advanceTime(700);
assert(!tipAt(35, 215), 'an empty title on a nearer element shows nothing');

console.log('title tooltip: ok');
