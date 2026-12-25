// Auto margins share what a block-level box leaves of its container, whatever
// it lays its own children out as (CSS 2.1 §10.3.3); floats and inline-level
// boxes have none.
//
// Regression: `margin: 0 auto` did not centre a flex or grid container.

const root = document.getElementById('root');
const at = (css, outer = '') => {
    root.innerHTML = `<div style="width:1000px;${outer}"><div id="b" style="${css}">x</div></div>`;
    const el = document.getElementById('b'), b = el.getBoundingClientRect(), o = el.parentNode.getBoundingClientRect();
    return `${Math.round(b.left - o.left)}/${Math.round(b.width)}`;
};
const is = (got, want, what) => assert(got === want, `${what}: at/width ${got}, not ${want}`);

for (const d of ['block', 'flow-root', 'flex', 'grid']) {
    is(at(`display:${d};width:380px;margin:0 auto`), '310/380', d + ' of a width');
    is(at(`display:${d};max-width:380px;margin:0 auto`), '310/380', d + ' of a greatest width');
    is(at(`display:${d};width:100%;max-width:380px;margin:0 auto`), '310/380', d + ' of a greatest width under 100%');
    is(at(`display:${d};box-sizing:content-box;width:300px;padding:10px;border:5px solid;margin:0 auto`), '335/330', d + ' with edges');
    is(at(`display:${d};width:380px;margin-left:auto`), '620/380', d + ' pushed to the end');
    is(at(`display:${d};width:380px;margin-left:auto;margin-right:20px`), '600/380', d + ' pushed up to its margin');
    is(at(`display:${d};width:1200px;margin:0 auto`), '0/1200', d + ' wider than its container');
    is(at(`display:${d};margin:0 auto`), '0/1000', d + ' of auto width');
    is(at(`display:${d};width:380px`, 'direction:rtl'), '620/380', d + ' in a container from right to left');
    is(at(`display:${d};float:left;width:380px;margin:0 auto`), '0/380', d + ' that floats');
    is(at(`display:${d};width:380px;margin:0 auto`, 'display:flex'), '310/380', d + ' as an item');
    is(at(`display:${d};width:380px;margin:0 auto`, 'display:grid'), '310/380', d + ' as an item of a grid');
    is(at(`display:${d};position:absolute;left:0;right:0;width:380px;margin:0 auto`, 'position:relative'), '310/380', d + ' between two offsets');
    is(at(`display:${d};position:absolute;width:380px;margin:0 auto`, 'position:relative'), '0/380', d + ' placed where it would stand');
}
for (const d of ['inline-block', 'inline-flex', 'inline-grid'])
    is(at(`display:${d};width:380px;margin:0 auto`), '0/380', d);
