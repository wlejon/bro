// Transform values between two others, and as getComputedStyle has them.
document.body.innerHTML = '<div id="t" style="width: 200px; height: 300px; font-size: 40px"></div>';
const t = document.getElementById('t');

function between(prop, from, to, at) {
    // Keyframes name properties as script does: transformOrigin.
    const key = prop.replace(/-./g, (s) => s[1].toUpperCase());
    const a = t.animate({ [key]: [from, to] }, { duration: 1000, fill: 'both' });
    a.pause();
    a.currentTime = at * 1000;
    const got = getComputedStyle(t).getPropertyValue(prop);
    a.cancel();
    return got;
}
function same(got, want, what) {
    assert(got === want, what + ': ' + JSON.stringify(got) + ', expected ' + JSON.stringify(want));
}
function computed(prop, value) {
    t.style.setProperty(prop, value);
    const got = getComputedStyle(t).getPropertyValue(prop);
    t.style.removeProperty(prop);
    return got;
}

same(between('translate', '0px', '100px 50%', 0.5), '50px 25%', 'translate fills up with 0px');
same(between('translate', '10px', '50%', 0.5), 'calc(25% + 5px)', 'px and % meet in calc()');
same(between('scale', '1', '2 1', 0.5), '1.5 1', 'scale');
same(between('scale', '1', '3', 0.5), '2', 'one factor where one will do');
same(between('rotate', 'none', 'x 90deg', 0.5), 'x 45deg', 'none turns about the other axis');
same(between('transform', 'none', 'translateX(50px)', 0.5), 'matrix(1, 0, 0, 1, 25, 0)', 'transform from none');
same(between('transform', 'rotate(0deg)', 'translateX(100px)', 0.5), 'matrix(1, 0, 0, 1, 50, 0)', 'through matrices');
same(between('transform-origin', 'left top', '100% 100% 20px', 0.5), '100px 150px 10px', 'transform-origin with a depth');

same(computed('transform-origin', '10% center'), '20px 150px', 'transform-origin');
same(computed('perspective-origin', 'bottom right'), '200px 300px', 'perspective-origin');
same(computed('perspective', '10em'), '400px', 'perspective');
same(computed('translate', '100px 0px'), '100px', 'translate drops what moves nothing');
same(computed('translate', '100px calc(10px - 10%)'), '100px calc(-10% + 10px)', 'translate with calc()');
same(computed('scale', '100% 200%'), '1 2', 'scale in percent');
same(computed('rotate', '400grad x'), 'x 360deg', 'rotate');
same(computed('transform', 'rotateX(360deg)'), 'matrix(1, 0, 0, 1, 0, 0)', 'a full turn is flat');

// A singular matrix has nothing in between: no transition starts.
t.style.transform = 'matrix(1, 0, 0, 1, 0, 0)';
t.style.transition = 'transform 10s linear';
getComputedStyle(t).transform;
t.style.transform = 'matrix(0, 0, 0, 0, 0, 0)';
same(getComputedStyle(t).transform, 'matrix(0, 0, 0, 0, 0, 0)', 'a singular matrix is taken at once');
assert(t.getAnimations().length === 0, 'and no transition runs');
