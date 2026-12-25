// What SVG's animation elements give at a time, read through animVal, the
// computed style, the matrix and the pixels. The <svg>'s own clock is set, so
// every time is exact.

const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
const eq = (got, want, what) => assert(got === want, `${what}: ${got}, not ${want}`);

document.body.innerHTML = `<svg id="s" width="200" height="200">
  <rect id="linear" width="10" height="10"><animate attributeName="x" from="0" to="100" dur="10s" fill="freeze"/></rect>
  <rect id="keys" width="10" height="10"><animate attributeName="x" values="0;10;100" keyTimes="0;0.5;1" dur="10s"/></rect>
  <rect id="steps" width="10" height="10"><animate attributeName="x" values="1;2;3;4" calcMode="discrete" dur="4s"/></rect>
  <rect id="paced" width="10" height="10"><animate attributeName="x" values="0;10;100" calcMode="paced" dur="10s"/></rect>
  <rect id="spline" width="10" height="10"><animate attributeName="x" values="0;100" calcMode="spline" keyTimes="0;1" keySplines="0.5 0 0.5 1" dur="10s"/></rect>
  <rect id="more" x="5" width="10" height="10">
    <animate attributeName="x" from="0" to="10" dur="10s" additive="sum" repeatCount="3" accumulate="sum"/></rect>
  <rect id="colour" width="10" height="10" fill="red"><animate attributeName="fill" from="#000000" to="#ff0000" dur="10s"/></rect>
  <rect id="set" width="10" height="10"><set attributeName="visibility" to="hidden" begin="2s" dur="2s"/></rect>
  <g id="turned" transform="translate(5 0)"><animateTransform attributeName="transform" type="translate" from="0 0" to="100 50" dur="10s"/></g>
  <g id="added" transform="translate(5 0)">
    <animateTransform attributeName="transform" type="translate" from="0 0" to="100 50" dur="10s" additive="sum"/></g>
  <g id="moved"><animateMotion path="M0 0 H100 V100" dur="10s" rotate="auto"/></g>
  <path id="way" d="M0 0 H50" fill="none"/>
  <g id="along"><animateMotion dur="10s"><mpath href="#way"/></animateMotion></g>
  <path id="shape" d="M0 0 H10 V10 H0 Z"><animate attributeName="d" to="M0 0 H30 V30 H0 Z" from="M0 0 H10 V10 H0 Z" dur="10s"/></path>
  <polygon id="points" points="0,0 10,0 10,10"><animate attributeName="points" from="0,0 10,0 10,10" to="0,0 20,0 20,20" dur="10s"/></polygon>
</svg>`;
flush();
const $ = (id) => document.getElementById(id);
const svg = $('s');
const x = (id) => $(id).x.animVal.value;
svg.pauseAnimations();
assert(svg.animationsPaused(), 'paused');

svg.setCurrentTime(5);
near(svg.getCurrentTime(), 5, 1e-6, 'getCurrentTime');
near(x('linear'), 50, 0.01, 'from and to');
eq($('linear').x.baseVal.value, 0, 'baseVal is as it was');
eq($('linear').getAttribute('x'), null, 'and the attribute');
near(x('keys'), 10, 0.01, 'values and keyTimes');
near(x('paced'), 50, 0.01, 'paced');
near(x('spline'), 50, 0.1, 'the middle of a spline');
near(x('more'), 10, 0.01, 'added to the base');
const fill = getComputedStyle($('colour')).fill;
assert(/^rgb\(12[78], 0, 0\)$/.test(fill), `a colour: ${fill}`);
near($('turned').getCTM().e, 50, 0.01, 'a transform in place of the base');
near($('added').getCTM().e, 55, 0.01, 'a transform added to the base');
near($('added').getCTM().f, 25, 0.01, 'its y');
near($('moved').getCTM().e, 100, 0.05, 'along a path');
near($('along').getCTM().e, 25, 0.05, 'along an <mpath>');
near($('shape').getBBox().width, 20, 0.05, 'a path between two');
near($('points').animatedPoints[1].x, 15, 0.01, 'points between two');

svg.setCurrentTime(2.5);
eq(x('steps'), 3, 'discrete');
assert(x('spline') < 15, `a spline starts slowly: ${x('spline')}`);
eq(getComputedStyle($('set')).visibility, 'hidden', '<set>');
near($('moved').getCTM().e, 50, 0.05, 'earlier on the path');

svg.setCurrentTime(7.5);
near($('moved').getCTM().f, 50, 0.05, 'round its corner');
near($('moved').getCTM().b, 1, 0.01, 'turned the way it goes');

svg.setCurrentTime(25);
near(x('more'), 30, 0.01, 'accumulated over two repeats');
near(x('linear'), 100, 0.01, 'frozen');
near(x('keys'), 0, 0.01, 'over');
eq(getComputedStyle($('set')).visibility, 'visible', '<set> over');

svg.setCurrentTime(0);
near(x('linear'), 0, 0.01, 'back at the start');
