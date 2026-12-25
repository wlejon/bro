// hyphens, line breaking inside words, hanging punctuation, emphasis marks and
// text-decoration-skip-ink (htmlayout, layout/text_breaks.cpp, hyphenate.cpp).
document.body.innerHTML = `<style>body{margin:0;background:#fff}
p,div{margin:0;font:20px/24px sans-serif;text-align:left;color:#000}</style>
<div id=holder></div>`;
const holder = document.getElementById('holder');
// Lays `text` out in `width` under `css`; answers its line count and the text of each line.
const lay = (text, width, css = '', lang = 'en') => {
    holder.innerHTML = `<p id=t lang="${lang}" style="width:${width}px;${css}"></p>`;
    const p = document.getElementById('t');
    p.textContent = text;
    flush();
    const node = p.firstChild, r = document.createRange(), lines = [];
    for (let i = 0; i < text.length; ++i) {
        r.setStart(node, i);
        r.setEnd(node, i + 1);
        const b = r.getBoundingClientRect();
        if (!(b.width > 0)) continue;
        const at = Math.round((b.top - p.getBoundingClientRect().top) / 24);
        lines[at] = (lines[at] || '') + text[i];
    }
    return { p, lines: lines.filter((l) => l !== undefined), height: p.getBoundingClientRect().height };
};
const show = (v) => JSON.stringify(v.lines);

// Soft hyphens: used by manual and auto, not by none, and none in a word that fits.
const soft = 'extra\u00ADordi\u00ADnary';
assert(lay(soft, 90).lines.length > 1, 'a soft hyphen breaks ' + show(lay(soft, 90)));
assert(lay(soft, 90, 'hyphens:none').height === 24, 'hyphens: none');
assert(lay(soft, 600).height === 24, 'nothing to break');

// auto divides English words at syllables, and only them.
const long = 'international understanding';
const auto = lay(long, 100, 'hyphens:auto');
assert(auto.lines.length > 2, 'auto ' + show(auto));
assert(auto.lines.join('').replace(/ /g, '') === long.replace(/ /g, ''), 'every letter once ' + show(auto));
assert(auto.lines.every((l) => l.trim().length >= 2), 'two letters at least ' + show(auto));
assert(lay(long, 100, 'hyphens:auto', 'xx').height === 48, 'no other language');
assert(lay(long, 100, 'hyphens:auto;hyphenate-limit-chars:20').height === 48, 'hyphenate-limit-chars');

// The hyphen takes room and is no character of the source.
const wide = lay(long, 100, 'hyphens:auto;hyphenate-character:\'=====\'');
assert(wide.lines[0].length < auto.lines[0].length, 'hyphenate-character ' + show(wide));
const whole = document.createRange();
whole.selectNodeContents(wide.p);
assert(whole.toString() === long, 'not in the text');

// Ideographs break anywhere but before a closing mark; keep-all keeps them.
const cjk = lay('日本語の文章、日本語の文章。', 100, '', 'ja');
assert(cjk.lines.length >= 3 && cjk.lines.every((l) => !'、。'.includes(l[0])), 'kinsoku ' + show(cjk));
assert(lay('日本語日本語日本語', 100, 'word-break:keep-all', 'ja').height === 24, 'keep-all');
assert(lay('abcdefghijklmnopqrstuvwxyz', 100, 'line-break:anywhere').height > 24, 'line-break: anywhere');
assert(lay('abc\u200Bdefghijklmn', 100).height === 48, 'a zero width space');

// A leading quote hangs outside the line.
const hung = lay('“Quoted” text', 300, 'hanging-punctuation:first');
const r = document.createRange();
r.setStart(hung.p.firstChild, 1);
r.setEnd(hung.p.firstChild, 2);
const gap = Math.abs(r.getBoundingClientRect().left - hung.p.getBoundingClientRect().left);
assert(gap < 0.6, 'the letter is at the edge: ' + gap);

// Emphasis marks make room for themselves above the line.
const marked = lay('marks', 300, 'text-emphasis:filled dot red');
assert(getComputedStyle(marked.p).textEmphasisStyle === 'filled dot', 'text-emphasis is a shorthand');
assert(marked.height > 24, 'room for the marks: ' + marked.height);

for (const [prop, value] of [['hyphens', 'manual'], ['line-break', 'auto'], ['hanging-punctuation', 'none'],
                             ['text-decoration-skip-ink', 'auto'], ['initial-letter', 'normal']])
    assert(getComputedStyle(document.body).getPropertyValue(prop) === value, prop + ' starts ' + value);
console.log('text breaks ok');
