// <input type=color>: any CSS colour is a value, `alpha` and `colorSpace`.
const input = document.createElement('input');
input.type = 'color';
const reads = (value, want, what) => { input.value = value; assert(input.value === want, (what || value) + ': ' + input.value + ', not ' + want); };

assert(input.value === '#000000' && input.alpha === false && input.colorSpace === 'limited-srgb', 'as it starts');
reads('#FfF', '#ffffff'); reads(' crimson ', '#dc143c'); reads('nonsense', '#000000'); reads('inherit', '#000000');
reads('currentColor', '#000000'); reads('transparent', '#000000'); reads('rgb(1,1,1,0.5)', '#010101');
reads('color(display-p3 1 0 0)', '#ff0000', 'outside sRGB'); reads('color(srgb 100% 0 none)', '#ff0000');

input.value = '#ffffff08'; input.alpha = true;
assert(input.hasAttribute('alpha') && input.value === 'color(srgb 1 1 1)', 'the value was made opaque before: ' + input.value);
reads('#ffffff08', 'color(srgb 1 1 1 / 0.031373)'); reads('rgb(1,1,1,0.5)', 'color(srgb 0.003922 0.003922 0.003922 / 0.501961)');
reads('transparent', 'color(srgb 0 0 0 / 0)'); reads('blue', 'color(srgb 0 0 1)');

input.setAttribute('colorspace', 'DISPLAY-P3');
assert(input.colorSpace === 'display-p3' && input.value.startsWith('color(display-p3 0 0 0.9'), 'converted: ' + input.value);
reads('crimson', 'color(display-p3 0.791711 0.191507 0.257367)'); reads('color(display-p3 3 none .2 / .6)', 'color(display-p3 3 0 0.2 / 0.6)');
input.alpha = false; assert(input.value === 'color(display-p3 3 0 0.2)', 'opaque: ' + input.value);
input.colorSpace = 'other'; assert(input.colorSpace === 'limited-srgb' && input.value[0] === '#', 'back to sRGB: ' + input.value);

// A value nobody set is read from the attribute again.
const plain = document.createElement('input');
plain.type = 'color'; plain.setAttribute('value', '#ffffff08');
assert(plain.value === '#ffffff', plain.value); plain.alpha = true;
assert(plain.value === 'color(srgb 1 1 1 / 0.031373)', 'its opacity is back: ' + plain.value);
