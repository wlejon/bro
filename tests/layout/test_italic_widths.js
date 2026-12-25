// Text is laid out with the widths of the font it is drawn in: an italic has
// letters of its own, in a family that has one.
//
// Regression: layout measured every italic in the upright font, so in a family
// whose italic is wider the spaces after a g or a y were gone.

const root = document.getElementById('root');
root.innerHTML = '<span id="s" style="white-space:pre"></span><p style="font-size:64px" id="p">a <em id="e">waiting time</em> b</p>';
const span = document.getElementById('s'), pen = document.createElement('canvas').getContext('2d');
const width = (el) => el.getBoundingClientRect().width;

for (const family of ['Georgia', 'Times New Roman', 'Cambria', 'DejaVu Serif', 'Liberation Serif', 'serif'])
    for (const style of ['', 'italic ', 'italic bold '])
        for (const text of ['waiting time', 'gg y', 'a']) {
            const font = `${style}64px ${family === 'serif' ? family : `"${family}"`}`;
            pen.font = font;
            span.style.font = font;
            span.textContent = text;
            const got = width(span), want = pen.measureText(text).width;
            assert(Math.abs(got - want) < 1.5, `${font}: "${text}" is ${got} wide in the page, and ${want} as drawn`);
        }

// A style that changes changes the width, and back again.
const em = document.getElementById('e');
document.getElementById('p').style.fontFamily = 'Georgia, serif';
const slanted = width(em);
em.style.fontStyle = 'normal';
const upright = width(em);
em.style.fontStyle = 'oblique 10deg';
assert(Math.abs(width(em) - slanted) < 1.5, 'an oblique with an angle is slanted too: ' + width(em) + ' for ' + slanted);
em.style.fontStyle = '';
assert(width(em) === slanted, 'the width of the italic comes back: ' + width(em) + ' for ' + slanted);
pen.font = '64px Georgia, serif';
assert(Math.abs(upright - pen.measureText('waiting time').width) < 1.5, 'and upright it is that of the upright font');
