// getComputedStyle of SVG's properties, and what an <svg> does not draw: it has
// no client rects and takes no focus.

const show = (html) => {
    document.body.innerHTML = `<svg width="200" height="100" style="font-size: 40px; color: rgb(0, 0, 255)">${html}</svg>`;
    flush();
    return document.querySelector('svg');
};
const $ = (id) => document.getElementById(id);
const is = (got, want, what) => assert(got === want, `${what}: ${JSON.stringify(got)}, not ${JSON.stringify(want)}`);

show('<rect id="r" width="9" height="9"/>');
const computed = (property, value, want = value) => {
    $('r').setAttribute('style', `${property}: ${value}`);
    is(getComputedStyle($('r')).getPropertyValue(property), want, `${property}: ${value}`);
};

computed('fill', 'currentcolor', 'rgb(0, 0, 255)');
computed('stroke', 'none');
computed('fill', 'url("https://example.com/") none');
computed('fill', 'url("https://example.com/") rgb(12, 34, 56)');
computed('fill-opacity', '50%', '0.5');
computed('stroke-opacity', '3', '1');
computed('stop-opacity', '-1', '0');
computed('stroke-width', '10', '10px');
computed('stroke-width', 'calc(10px + 0.5em)', '30px');
computed('stroke-width', 'calc(10px - 0.5em)', '0px');
computed('stroke-width', '40%');
computed('stroke-dashoffset', 'calc(10px - 0.5em)', '-10px');
computed('stroke-dashoffset', '1in', '96px');
computed('stroke-dasharray', 'none');
computed('stroke-dasharray', '10px 20% 30px', '10px, 20%, 30px');
computed('stroke-dasharray', '0, 5', '0px, 5px');
computed('x', '0.5em', '20px');
computed('rx', 'auto');
computed('rx', 'calc(10px - 0.5em)', '0px');
for (const [order, want] of [['normal'], ['fill'], ['fill stroke', 'fill'], ['fill markers'], ['stroke fill markers', 'stroke'],
    ['stroke markers fill', 'stroke markers'], ['markers fill stroke', 'markers'], ['markers stroke fill', 'markers stroke']])
    computed('paint-order', order, want || order);

// Geometry and transforms that attributes give.
show('<circle id="c" cx="20" cy="1in" r="10%"/><g id="g" transform="translate(200)"/>'
    + '<symbol id="s" transform="scale(2)"/><g id="styled" transform="translate(5)" style="transform: none"/>');
is(getComputedStyle($('c')).cx, '20px', 'cx');
is(getComputedStyle($('c')).cy, '96px', 'cy');
is(getComputedStyle($('c')).r, '10%', 'r');
is(getComputedStyle($('g')).transform, 'matrix(1, 0, 0, 1, 200, 0)', 'transform of a <g>');
is(getComputedStyle($('s')).transform, 'matrix(2, 0, 0, 2, 0, 0)', 'of a <symbol>');
is(getComputedStyle($('styled')).transform, 'none', 'a sheet is over the attribute');

// What is never drawn has a display all the same, which HTML's hidden elements
// of the same name do not get by it.
const root = show('');
for (const name of ['defs', 'title', 'desc', 'metadata', 'symbol', 'marker', 'clipPath', 'mask', 'linearGradient',
    'radialGradient', 'pattern', 'script', 'style']) {
    const el = document.createElementNS(root.namespaceURI, name);
    root.append(el);
    is(getComputedStyle(el).display, 'inline', `display of <${name}>`);
    el.setAttribute('display', 'block');
    is(getComputedStyle(el).display, 'block', `display="block" of <${name}>`);
    el.remove();
}
const htmlStyle = document.body.appendChild(document.createElement('style'));
is(getComputedStyle(htmlStyle).display, 'none', "HTML's <style>");

// Inside a <use>, whose own x and y are its style's too.
show('<defs><g id="shape"><rect width="1" height="1"/></g></defs><use id="u" href="#shape" x="1" y="2"/>');
is(getComputedStyle($('u')).x + ' ' + getComputedStyle($('u')).y, '1px 2px', 'x and y of a <use>');

// A property there is none of is not kept; the style attribute is as written
// until a declaration changes.
show('<text id="t" style="fill: red">a</text>');
$('t').style.setProperty('glyph-orientation-horizontal', '90deg');
is($('t').style.length, 1, 'an unknown property is not set');
is($('t').getAttribute('style'), 'fill: red', 'nor is the attribute rewritten');
$('t').setAttribute('glyph-orientation-horizontal', '90deg');
is(getComputedStyle($('t')).getPropertyValue('glyph-orientation-horizontal'), '', 'nor is it an attribute with a style');
$('t').style.stroke = 'blue';
is($('t').getAttribute('style'), 'fill: red; stroke: blue;', 'a change writes the declarations');
is($('t').cloneNode().getAttribute('style'), 'fill: red; stroke: blue;', 'a clone has them');

show('<path id="p" d="M0 0h9" style="marker: url(#m)"/>');
for (const at of ['start', 'mid', 'end'])
    assert(getComputedStyle($('p')).getPropertyValue('marker-' + at).includes('#m'), 'marker says marker-' + at);

// What is not drawn.
show('<defs id="defs" tabindex="0"><rect id="inside" tabindex="0" width="5" height="5"/></defs>'
    + '<linearGradient id="gradient" tabindex="0"/><filter><feFlood id="flood" tabindex="0"/></filter>'
    + '<g style="display: none"><rect id="hidden" tabindex="0" width="5" height="5"/></g>'
    + '<g><rect id="shown" tabindex="0" width="5" height="5"/></g>');
for (const id of ['defs', 'inside', 'gradient', 'flood', 'hidden']) {
    $(id).focus();
    assert(document.activeElement !== $(id), `${id} takes no focus`);
}
for (const id of ['inside', 'hidden']) is($(id).getClientRects().length, 0, `${id} has no rects`);
$('shown').focus();
is(document.activeElement, $('shown'), 'one that is drawn takes it');
is($('shown').getClientRects().length, 1, 'and has its rect');
