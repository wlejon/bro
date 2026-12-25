// A line break that ends a block makes no line after it, whether it stands in the
// block itself or in inline elements of it.
const css = 'margin:0;font:13px/20px monospace;width:400px;';
const lines = (html, style = '') => {
    document.body.innerHTML = `<pre style="${css}${style}">\n${html}</pre>`;
    flush();
    return Math.round(document.querySelector('pre').getBoundingClientRect().height / 20);
};
const cases = [
    ['a\n', 1], ['<span>a\n</span>', 1], ['<span>a\n</span><span>b\n</span>', 2], ['<span><b>a</b>\n</span>', 1], ['<span><b>a\n</b></span>', 1],
    ['a\n\n', 2], ['<span>a\n</span><span>\n</span>', 2], ['<span>a<br></span>', 1], ['<span>a<br></span><br>', 2], ['<span>a\n</span>b', 2], ['<span>a\n</span> ', 2],
];
for (const space of ['pre', 'pre-wrap', 'break-spaces']) for (const display of ['block', 'inline-block', 'flow-root'])
    for (const [html, want] of cases) {
        const got = lines(html, `white-space:${space};display:${display}`);
        assert(got === want, `${space} ${display} ${JSON.stringify(html)}: ${got} lines, not ${want}`);
    }
// One whose end takes room stands on a line of its own.
assert(lines('<span style="padding-right:10px">a\n</span>') === 2, 'padding at the end of an inline element makes a line');
document.body.innerHTML = '';
