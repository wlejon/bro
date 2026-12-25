// color-mix() by space and hue, colours made from others, the predefined
// spaces, contrast-color() and what color-scheme makes of system colours.
const near = (got, want, what, by = 3) => assert(got.every((v, i) => Math.abs(v - want[i]) <= by), `${what}: ${got}, not ${want}`);
document.body.innerHTML = '<style>*{margin:0} div{width:20px;height:20px}</style><div id=e></div>';
const e = document.getElementById('e');
const of = (color) => {
    e.style.backgroundColor = ''; e.style.backgroundColor = color; flush();
    assert(e.style.backgroundColor !== '', 'taken: ' + color);
    const p = getPixel(10, 10);
    return [p.r, p.g, p.b];
};
near(of('color-mix(in srgb, red, blue)'), [128, 0, 128], 'in srgb');
near(of('color-mix(in srgb, red 25%, blue)'), [64, 0, 191], 'by share');
near(of('color-mix(in srgb-linear, red, blue)'), [188, 0, 188], 'in linear light');
near(of('color-mix(in hsl, red, blue)'), [255, 0, 255], 'the shorter way round');
near(of('color-mix(in hsl longer hue, red, blue)'), [0, 255, 0], 'the longer way round');
near(of('color-mix(in oklab, white, black)'), [99, 99, 99], 'in oklab');
near(of('rgb(from rgb(10 20 30) b g r)'), [30, 20, 10], 'channels swapped');
near(of('hsl(from red calc(h + 120) s l)'), [0, 255, 0], 'a hue turned');
near(of('color(srgb 1 0.5 0)'), [255, 128, 0], 'srgb');
near(of('color(srgb-linear 0.2140 0.2140 0.2140)'), [127, 127, 127], 'srgb-linear');
near(of('color(xyz-d65 0.4124 0.2126 0.0193)'), [255, 0, 0], 'xyz');
near(of('color(display-p3 1 1 1)'), [255, 255, 255], 'display-p3');
near(of('color(prophoto-rgb 1 1 1)'), [255, 255, 255], 'prophoto-rgb');
near(of('contrast-color(white)'), [0, 0, 0], 'on white');
near(of('contrast-color(#003)'), [255, 255, 255], 'on dark blue');
e.style.colorScheme = 'light';
const light = of('Canvas');
e.style.colorScheme = 'dark';
const dark = of('Canvas');
assert(light[0] > 200 && dark[0] < 90, `Canvas by scheme: ${light} and ${dark}`);
console.log('color spaces ok');
