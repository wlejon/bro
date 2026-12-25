// RTF as Word, Outlook and Apple's programs put it into files and on the clipboard,
// and Markdown's formulas.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const read = (rtf) => bro.doc.read(Uint8Array.from(rtf, (c) => c.charCodeAt(0)));
const text = (x) => bro.doc.toText(x).trim();

// ---- Word
const cell = '\\clvertalt\\clbrdrt\\brdrs\\brdrw10 \\clbrdrl\\brdrs\\brdrw10 \\clbrdrb\\brdrs\\brdrw10 \\clbrdrr\\brdrs\\brdrw10 \\cltxlrtb';
const row = '\\trowd \\irow0\\irowband0\\ts11\\trgaph108\\trleft0' + cell + '\\clwWidth4428\\cellx4428' + cell + '\\clcbpat3\\clwWidth4428\\cellx8856';
const word = read('{\\rtf1\\adeflang1025\\ansi\\ansicpg1252\\uc1\\deff31506\\stshfdbch0'
    + '{\\fonttbl{\\f0\\fbidi \\froman\\fcharset0\\fprq2{\\*\\panose 02020603050405020304}Times New Roman;}{\\f3\\fbidi \\froman\\fcharset2\\fprq2 Symbol;}{\\f31506\\fbidi \\fswiss\\fcharset0\\fprq2 Calibri;}}'
    + '{\\colortbl;\\red0\\green0\\blue0;\\red192\\green0\\blue0;\\red255\\green242\\blue204;}'
    + '{\\stylesheet{\\ql \\li0\\ri0\\rtlch\\fcs1 \\af0\\ltrch\\fcs0 \\f31506\\fs22 \\snext0 \\sqformat Normal;}{\\s1\\ql \\outlinelevel0\\f31506\\fs32\\b \\sbasedon0 \\snext0 heading 1;}{\\*\\cs10 \\additive Default Paragraph Font;}}\r\n'
    + '{\\*\\listtable{\\list\\listtemplateid1\\listhybrid{\\listlevel\\levelnfc23\\levelnfcn23\\leveljc0\\levelfollow0\\levelstartat1{\\leveltext\\leveltemplateid67698689\\\'01\\u-3913 ?;}{\\levelnumbers;}\\f3\\fi-360\\li720 }{\\listname ;}\\listid100}}{\\*\\listoverridetable{\\listoverride\\listid100\\listoverridecount0\\ls1}}'
    + '{\\*\\generator Microsoft Word 16.0;}{\\info{\\title A title}{\\author Ann}{\\creatim\\yr2024\\mo5\\dy6}}\\paperw12240\\paperh15840\\margl1440\\margr1440\r\n'
    + '\\pard\\plain \\s1\\ql \\outlinelevel0\\f31506\\fs32\\b {\\rtlch\\fcs1 \\af0 \\ltrch\\fcs0 Title\\par }'
    + '\\pard\\plain \\qc \\f31506\\fs22 {Some }{\\b\\cf2 bold}{ caf\\\'e9 \\u8364\\\'80 and \\u1046?.}{\\cs16\\super \\chftn {\\footnote \\pard\\plain \\s15 {\\cs16\\super \\chftn } A note.}}{\\field{\\*\\fldinst { HYPERLINK "https://example.com/" }}{\\fldrslt {\\ul\\cf1 site}}}{\\par }'
    + '{\\listtext\\pard\\plain\\f3 \\\'b7\\tab}\\pard\\plain \\ql \\fi-360\\li720\\ls1\\ilvl0 \\f31506\\fs22 {One\\par {\\listtext\\pard\\plain\\f3 \\\'b7\\tab}Two\\par }'
    + row + '\\pard\\plain \\intbl \\f31506\\fs22 {A\\cell B\\cell }\\pard \\intbl {' + row + '\\row }\\pard\\plain \\f31506\\fs22 {After\\par }}');
eq(word.blocks.map((b) => b.type), ['heading', 'paragraph', 'list', 'table', 'paragraph'], 'Word');
eq([text([word.blocks[0]]), word.blocks[0].level, word.properties.title, word.properties.creator], ['Title', 1, 'A title', 'Ann'], 'its heading');
const p = word.blocks[1], run = (t) => p.runs.find((r) => r.text === t);
eq([p.align, run('bold').bold, run('bold').color, run('site').link, text([p])], ['center', true, '#C00000', 'https://example.com/', 'Some bold caf\u00e9 \u20ac and \u0416.site'], 'its text');
eq(text([{ type: 'paragraph', runs: p.runs.find((r) => r.note !== undefined).note }]), 'A note.', 'its note');
eq([word.blocks[2].ordered, word.blocks[2].items.map((i) => text(i.blocks))], [false, ['One', 'Two']], 'its list');
const cells = word.blocks[3].rows[0].cells;
eq([cells.map((c) => text(c.blocks)), cells[1].fill, word.blocks[3].widths.map(Math.round)], [['A', 'B'], '#FFF2CC', [221, 221]], 'its table');

// ---- Outlook: HTML inside of RTF, both of which say the same
const mail = read('{\\rtf1\\ansi\\ansicpg1252\\fromhtml1 \\fbidi \\deff0{\\fonttbl{\\f0\\fswiss\\fcharset0 Arial;}}{\\colortbl\\red0\\green0\\blue0;}\r\n{\\*\\htmltag19 <html>}{\\*\\htmltag64 <p>}\\htmlrtf {\\htmlrtf0 Dear {\\*\\htmltag84 <b>}\\htmlrtf {\\b \\htmlrtf0 Ann{\\*\\htmltag92 </b>}\\htmlrtf }\\htmlrtf0 ,{\\*\\htmltag72 </p>}\\htmlrtf\\par}\\htmlrtf0}');
eq([mail.text().trim(), mail.blocks[0].runs.find((r) => r.text === 'Ann').bold], ['Dear Ann,', true], 'Outlook');

// ---- Apple's TextEdit and Notes
const apple = read('{\\rtf1\\ansi\\ansicpg1252\\cocoartf2761\n\\cocoatextscaling0\\cocoaplatform0{\\fonttbl\\f0\\fswiss\\fcharset0 Helvetica-Bold;\\f1\\fswiss\\fcharset0 Helvetica;}\n{\\colortbl;\\red255\\green255\\blue255;\\red0\\green0\\blue0;}\n{\\*\\expandedcolortbl;;\\cssrgb\\c0\\c0\\c0;}\n\\paperw11900\\paperh16840\\margl1440\\margr1440\\vieww11520\\viewh8400\\viewkind0\n\\pard\\tx560\\tx1120\\pardirnatural\\partightenfactor0\n\n\\f0\\b\\fs24 \\cf2 Hello\n\\f1\\b0  caf\\\'e9\\\nNext \\uc0\\u8364 5}');
eq([apple.text(), apple.blocks[0].runs[0].bold, apple.blocks[0].runs[1].bold], ['Hello caf\u00e9\nNext \u20ac5', true, undefined], 'Apple');

// ---- Markdown with formulas, as GitHub and pandoc have them
const m = bro.doc.fromMarkdown('So $x^2$ costs $5 or $6, not \\$y\\$.\n\n$$\n\\frac{a}{b}\n= c\n$$\n\n```math\nx_1\n```\n\nOne $$y$$ too.\n');
eq(m.map((b) => b.type), ['paragraph', 'paragraph', 'paragraph', 'paragraph'], 'Markdown');
eq(m.map((b) => b.runs.filter((r) => r.math).map((r) => !!r.display)), [[false], [true], [true], [true]], 'its formulas');
assert(/<msup>/.test(m[0].runs[1].math) && /<mfrac>/.test(m[1].runs[0].math) && /<msub>/.test(m[2].runs[0].math), 'as MathML');
eq(m[0].runs[2].text, ' costs $5 or $6, not $y$.', 'and sums of money');
const again = bro.doc.fromMarkdown(bro.doc.toMarkdown(m));
eq(again.map((b) => b.runs.map((r) => r.math ? 1 : r.text)), m.map((b) => b.runs.map((r) => r.math ? 1 : r.text)), 'written and read again');
