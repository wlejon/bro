// composite add and accumulate, iterationComposite, keyframe values that stand
// for others (inherit, var(), currentcolor, em), and commitStyles() on a stack.

const near = (a, b, msg) => assert(Math.abs(a - b) < 0.02, `${msg}: ${a}, want ${b}`);

const parent = document.createElement('div');
parent.style.opacity = '0.5';
parent.style.color = 'rgb(10, 20, 30)';
const el = document.createElement('div');
parent.appendChild(el);
document.body.appendChild(parent);
const css = (p) => getComputedStyle(el)[p];

function halfway(keyframes, options = {}) {
    const a = el.animate(keyframes, { duration: 1000, ...options });
    a.pause();
    a.currentTime = options.at ?? 500;
    return a;
}

// --- add, accumulate
{
    el.style.marginLeft = '10px';
    const a = halfway({ marginLeft: ['20px', '40px'] }, { composite: 'add' });
    near(parseFloat(css('marginLeft')), 40, 'add goes on top of the style');
    const b = halfway({ marginLeft: ['100px', '100px'], composite: ['accumulate', 'accumulate'] });
    near(parseFloat(css('marginLeft')), 140, 'and on top of the animation below');
    b.cancel();
    a.effect.composite = 'replace';
    near(parseFloat(css('marginLeft')), 30, 'replace does not');
    a.cancel();
    el.style.marginLeft = '';
}
{
    el.style.transform = 'translateX(10px)';
    const a = halfway({ transform: ['scale(2)', 'scale(2)'] }, { composite: 'add' });
    assert(css('transform') === 'matrix(2, 0, 0, 2, 10, 0)', 'a transform added comes after: ' + css('transform'));
    a.cancel();
    const b = halfway({ transform: ['translateX(30px)', 'translateX(30px)'] }, { composite: 'accumulate' });
    assert(css('transform') === 'matrix(1, 0, 0, 1, 40, 0)', 'accumulated, the numbers add: ' + css('transform'));
    b.cancel();
    el.style.transform = '';
}

// --- iterationComposite
{
    const a = halfway({ marginLeft: ['0px', '100px'] },
                      { iterations: 3, iterationComposite: 'accumulate', at: 2500 });
    near(parseFloat(css('marginLeft')), 250, 'the third iteration starts where the second ended');
    a.cancel();
}

// --- values that stand for others
{
    let a = halfway({ opacity: ['inherit', 'inherit'] });
    near(parseFloat(css('opacity')), 0.5, 'inherit is the parent\'s value');
    a.cancel();
    a = halfway({ opacity: ['initial', '0'] });
    near(parseFloat(css('opacity')), 0.5, 'initial blends as the initial value');
    a.cancel();
    el.style.setProperty('--m', '20px');
    a = halfway({ margin: ['0px', 'var(--m)'] });
    near(parseFloat(css('marginTop')), 10, 'var() in a shorthand');
    a.cancel();
    a = halfway({ backgroundColor: ['currentcolor', 'currentcolor'] });
    assert(css('backgroundColor') === 'rgb(10, 20, 30)', 'currentcolor: ' + css('backgroundColor'));
    a.cancel();
    el.style.fontSize = '10px';
    a = halfway({ marginLeft: ['0px', '2em'] });
    near(parseFloat(css('marginLeft')), 10, 'px to em');
    a.cancel();
}

// --- commitStyles() counts what is under it once
{
    el.style.opacity = '0.1';
    const a = halfway({ opacity: ['0.2', '0.2'] }, { composite: 'add' });
    a.commitStyles();
    near(parseFloat(el.style.opacity), 0.3, 'the style and the effect');
    a.cancel();
    el.style.opacity = '0.1';
    const done = el.animate({ opacity: 0.7 }, 100);
    done.finish();
    done.commitStyles();
    near(parseFloat(el.style.opacity), 0.7, 'the end of one that does not fill');
}

parent.remove();
