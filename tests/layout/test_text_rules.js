// text-transform, hyphenate-limit-lines, text-align-last, text-justify,
// text-indent's keywords, break-spaces and text-autospace.
document.body.innerHTML = `<style>body{margin:0;background:#fff}
p{margin:0;font:20px/24px sans-serif;color:#000}</style><div id=holder></div>`;
const holder = document.getElementById('holder');
const make = (html, css = '', lang = 'en') => {
    holder.innerHTML = `<p id=t lang="${lang}" style="${css}">${html}</p>`;
    flush();
    return document.getElementById('t');
};
// The rectangle of characters [from, to) of the paragraph's first text.
const rect = (p, from, to) => {
    const r = document.createRange();
    r.setStart(p.firstChild, from);
    r.setEnd(p.firstChild, to);
    return r.getBoundingClientRect();
};
const near = (a, b, by = 1) => Math.abs(a - b) <= by;

// Case mapping, in the text shown and in its width.
assert(make('straße', 'text-transform:uppercase').innerText === 'STRASSE', 'sharp s: ' + make('straße', 'text-transform:uppercase').innerText);
assert(make('istanbul', 'text-transform:uppercase', 'tr').innerText === 'İSTANBUL', 'Turkish i');
assert(make('ab<b>cd</b> ef', 'text-transform:capitalize').innerText === 'Abcd Ef', 'a word over two elements');
{
    const width = (html, css) => make(`<span id=s>${html}</span>`, css) && document.getElementById('s').getBoundingClientRect().width;
    const shown = width('straße', 'text-transform:uppercase'), plain = width('STRASSE', '');
    assert(near(shown, plain, 0.6), `as wide as what is shown: ${shown} and ${plain}`);
    const flex = make('straße', 'display:inline-flex;text-transform:uppercase').getBoundingClientRect().width;
    assert(near(flex, plain, 0.6), `in a flex container: ${flex}`);
}

// Fewer hyphens, more lines or longer ones.
{
    const text = 'international understanding misunderstanding characteristically';
    const free = make(text, 'width:80px;hyphens:auto').getBoundingClientRect().height;
    const none = make(text, 'width:80px;hyphens:auto;hyphenate-limit-lines:0').getBoundingClientRect().height;
    assert(none === 96 && free > none, `hyphenate-limit-lines: ${free} and ${none}`);
}

// The last line, and one line alone.
{
    let p = make('one two', 'width:300px;text-align-last:right');
    assert(near(rect(p, 4, 7).right, 300), 'text-align-last: right');
    p = make('one two', 'width:300px;text-align-last:justify');
    assert(near(rect(p, 0, 3).left, 0) && near(rect(p, 4, 7).right, 300), 'text-align-last: justify');
    p = make('one two', 'width:300px;text-align-last:justify;text-justify:none');
    assert(rect(p, 4, 7).right < 150, 'text-justify: none');
    p = make('abcd', 'width:300px;text-align-last:justify;text-justify:inter-character');
    assert(near(rect(p, 3, 4).right, 300) && rect(p, 1, 2).left > 60, 'inter-character: ' + rect(p, 1, 2).left);
    p = make('日本語', 'width:300px;text-align-last:justify', 'ja');
    assert(near(rect(p, 2, 3).right, 300), 'between ideographs: ' + rect(p, 2, 3).right);
}

// text-indent.
{
    const p = make('aa<br>bb', 'width:300px;text-indent:40px hanging');
    assert(near(rect(p, 0, 2).left, 0), 'hanging: the first line');
    const second = document.createRange();
    second.selectNodeContents(p.lastChild);
    assert(near(second.getBoundingClientRect().left, 40), 'hanging: the second line');
    const each = make('aa<br>bb', 'width:300px;text-indent:40px each-line');
    second.selectNodeContents(each.lastChild);
    assert(near(second.getBoundingClientRect().left, 40), 'each-line');
}

// Spaces that hang, and spaces that wrap.
{
    const spaces = 'a' + ' '.repeat(40);
    assert(make(spaces, 'width:60px;white-space:pre-wrap').getBoundingClientRect().height === 24, 'pre-wrap hangs its spaces');
    assert(make(spaces, 'width:60px;white-space:break-spaces').getBoundingClientRect().height > 24, 'break-spaces wraps them');
}

// An eighth of an em between an ideograph and a letter.
{
    const width = (css) => make('<span id=s>国a国</span>', css, 'ja') && document.getElementById('s').getBoundingClientRect().width;
    const spaced = width(''), plain = width('text-autospace:no-autospace');
    assert(near(spaced - plain, 5, 0.6), `text-autospace: ${spaced} and ${plain}`);
}

// Ruby: over the middle of its base, which is given the room it needs.
{
    const p = make('<ruby id=r>漢<rt id=a>x</rt></ruby>後', '', 'ja');
    const base = document.createRange();
    base.selectNodeContents(document.getElementById('r').firstChild);
    const b = base.getBoundingClientRect();
    const a = document.getElementById('a').getBoundingClientRect();
    assert(getComputedStyle(document.getElementById('r')).display === 'ruby', 'display: ruby');
    assert(near((a.left + a.right) / 2, (b.left + b.right) / 2), `ruby over its base: ${a.left} ${a.right} and ${b.left} ${b.right}`);
    assert(a.bottom <= b.top + 1, `ruby above its base: ${a.bottom} and ${b.top}`);
    base.selectNodeContents(p.lastChild);
    assert(near(base.getBoundingClientRect().left, b.right), 'what follows the base is next to it');
    make('<ruby id=r>漢<rt id=a>annotation</rt></ruby>後', '', 'ja');
    const wide = document.getElementById('a').getBoundingClientRect();
    base.selectNodeContents(document.getElementById('t').lastChild);
    assert(near(base.getBoundingClientRect().left, wide.right), 'a wide annotation widens its base');
}

// text-box-trim takes the leading off.
{
    const whole = make('Hx', 'line-height:60px').getBoundingClientRect().height;
    const trimmed = make('Hx', 'line-height:60px;text-box:trim-both cap alphabetic').getBoundingClientRect().height;
    const start = make('Hx', 'line-height:60px;text-box:trim-start cap alphabetic').getBoundingClientRect().height;
    assert(whole === 60 && trimmed > 10 && trimmed < 18, `text-box-trim: ${whole} and ${trimmed}`);
    assert(start > trimmed && start < whole, `trim-start: ${start}`);
}
console.log('text rules ok');
