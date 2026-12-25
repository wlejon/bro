// EPUB: a book written with all it can have and read back, and an EPUB 2 book with
// an NCX put together by hand.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const fails = (f) => { try { f(); return ''; } catch (e) { return e.message; } };
const PNG = 'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==';

const blocks = [
    { type: 'heading', level: 1, id: 'one', runs: 'One & only' },
    { type: 'paragraph', runs: ['Text', { note: 'Said <so>' }, ' and ', { latex: 'x^2' }, '. See ', { text: 'two', link: '#two' }, ' or ', { text: 'nowhere', link: '#gone' }, '.'] },
    { type: 'heading', level: 2, runs: 'Part' },
    { type: 'paragraph', runs: [{ image: PNG, alt: 'A dot' }] },
    { type: 'heading', level: 1, id: 'two', runs: 'Two' },
    { type: 'paragraph', runs: [{ text: 'Lettered', font: 'Own' }] },
];
// Enough of a font for its kind to be told.
const font = Uint8Array.from([0x77, 0x4f, 0x46, 0x32, 0, 1, 0, 0]);
const options = { format: 'epub', language: 'fr', cover: PNG, accessible: true, fonts: [{ family: 'Own', source: font }], properties: { title: 'A <book>', creator: 'Ann' } };
const bytes = bro.doc.toBytes(blocks, options), zip = bro.zip.open(bytes), text = (name) => zip.text('OEBPS/' + name);
eq(zip.names()[0], 'mimetype', 'the first file');
const opf = text('content.opf');
assert(/<item id="chapter1"[^>]*properties="mathml"/.test(opf) && !/<item id="chapter2"[^>]*properties/.test(opf), 'which files have formulas: ' + opf);
assert(/href="fonts\/font1.woff2" media-type="font\/woff2"/.test(opf) && opf.includes('accessModeSufficient') && /properties="cover-image"/.test(opf), 'the font, the cover and what is told of access');
assert(/font-family:'Own'/.test(text('style.css')), 'the font has a rule');
const one = text('chapter1.xhtml');
assert(/epub:type="noteref"/.test(one) && /<aside epub:type="footnote"/.test(one) && one.includes('alt="A dot"') && one.includes('href="chapter2.xhtml#two"') && !one.includes('#gone'), 'a chapter: ' + one);
assert(text('nav.xhtml').includes('epub:type="landmarks"') && (text('toc.ncx').match(/<navPoint /g) || []).length === 3, 'both lists of contents');
eq(fails(() => bro.doc.toBytes([{ type: 'paragraph', runs: [{ image: PNG }] }], options)).includes('alt'), true, 'a picture nobody described');

const d = bro.doc.read(bytes), heads = d.blocks.filter((b) => b.type === 'heading');
eq([d.properties.title, d.properties.creator, d.language, d.cover.length > 0], ['A <book>', 'Ann', 'fr', true], 'what the book says of itself');
eq(d.contents.map((c) => [c.text, c.level]), [['One & only', 1], ['Part', 2], ['Two', 1]], 'its contents');
eq(d.contents.map((c) => c.link), heads.map((h) => '#' + h.id), 'which lead to the headings');
const runs = d.blocks.find((b) => b.type === 'paragraph' && b.runs.some((r) => r.note !== undefined)).runs;
assert(runs.some((r) => r.note !== undefined && JSON.stringify(r.note).includes('Said <so>')) && runs.some((r) => /<msup>/.test(r.math || '')), 'a note and a formula: ' + JSON.stringify(runs));
eq(runs.find((r) => r.text === 'two').link, '#' + heads[2].id, 'a link into another chapter');

// ---- EPUB 2, as older programs wrote it
const page = (body) => '<?xml version="1.0" encoding="utf-8"?>\n<!DOCTYPE html PUBLIC "-//W3C//DTD XHTML 1.1//EN" "http://www.w3.org/TR/xhtml11/DTD/xhtml11.dtd">\n<html xmlns="http://www.w3.org/1999/xhtml"><head><title>x</title><link rel="stylesheet" type="text/css" href="../Styles/main.css"/></head><body>' + body + '</body></html>';
const old = bro.zip.create();
old.add('mimetype', 'application/epub+zip', { store: true });
old.add('META-INF/container.xml', '<?xml version="1.0"?><container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="OPS/book.opf" media-type="application/oebps-package+xml"/></rootfiles></container>');
old.add('OPS/book.opf', '<?xml version="1.0"?><package xmlns="http://www.idpf.org/2007/opf" unique-identifier="bookid" version="2.0"><metadata xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:opf="http://www.idpf.org/2007/opf"><dc:title>Old tales</dc:title><dc:creator opf:role="aut">Bea</dc:creator><dc:language>en</dc:language><dc:identifier id="bookid">x-1</dc:identifier><meta name="cover" content="pic"/></metadata>'
    + '<manifest><item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/><item id="c2" href="Text/second%20tale.xhtml" media-type="application/xhtml+xml"/><item id="c1" href="Text/first.xhtml" media-type="application/xhtml+xml"/><item id="css" href="Styles/main.css" media-type="text/css"/><item id="pic" href="Images/dot.png" media-type="image/png"/></manifest><spine toc="ncx"><itemref idref="c1"/><itemref idref="c2"/></spine></package>');
old.add('OPS/toc.ncx', '<?xml version="1.0"?><!DOCTYPE ncx PUBLIC "-//NISO//DTD ncx 2005-1//EN" "http://www.daisy.org/z3986/2005/ncx-2005-1.dtd"><ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1"><head/><docTitle><text>Old tales</text></docTitle><navMap><navPoint id="a" playOrder="1"><navLabel><text>The first</text></navLabel><content src="Text/first.xhtml"/><navPoint id="b" playOrder="2"><navLabel><text>Its end</text></navLabel><content src="Text/first.xhtml#end"/></navPoint></navPoint><navPoint id="c" playOrder="3"><navLabel><text>The second</text></navLabel><content src="Text/second%20tale.xhtml"/></navPoint></navMap></ncx>');
old.add('OPS/Styles/main.css', 'p.t { text-align: center; font-weight: bold }\n.i { font-style: italic }');
old.add('OPS/Text/first.xhtml', page('<p class="t">The first</p><p>Once <span class="i">upon</span> a time.<br/>And <a href="second%20tale.xhtml">so on</a>.</p><p id="end">The end.</p>'));
old.add('OPS/Text/second tale.xhtml', page('<h2>The second</h2><p><img src="../Images/dot.png" alt="dot"/></p>'));
old.add('OPS/Images/dot.png', Uint8Array.from(atob(PNG.split(',')[1]), (c) => c.charCodeAt(0)));
const o = bro.doc.read(old.finish()), b = o.blocks;
eq([o.properties.title, o.properties.creator, o.language, o.cover.length > 0], ['Old tales', 'Bea', 'en', true], 'an old book');
eq(b.map((x) => x.type), ['heading', 'paragraph', 'paragraph', 'pageBreak', 'heading', 'paragraph'], 'a title that was a paragraph is a heading');
eq(o.contents.map((c) => [c.text, c.level, c.link]), [['The first', 1, '#' + b[0].id], ['Its end', 2, '#end'], ['The second', 1, '#' + b[4].id]], 'the NCX');
eq([b[0].align, b[1].runs.find((r) => r.text === 'upon').italic, b[1].runs.find((r) => r.text === 'so on').link], ['center', true, '#' + b[4].id], 'its looks and links');
assert(b[5].runs[0].image instanceof Uint8Array && b[5].runs[0].alt === 'dot', 'its picture');
