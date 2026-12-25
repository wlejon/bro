// bro.doc: a file made by hand with controls around rows, cells and paragraphs, looks
// the blocks have no words for, and text they cannot say. What is changed is changed in
// place, and what a change would lose is refused.
const { report } = require('./keep_report.js');
const told = report('bro.doc keeps more');
const HEAD = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n', OPEN = 'http://schemas.openxmlformats.org/', REL = OPEN + 'officeDocument/2006/relationships/', WORD = 'application/vnd.openxmlformats-officedocument.wordprocessingml.';
const r = (text, props = '') => '<w:r>' + (props && '<w:rPr>' + props + '</w:rPr>') + (/^\s|\s$/.test(text) ? '<w:t xml:space="preserve">' : '<w:t>') + text + '</w:t></w:r>', p = (inner, props = '') => '<w:p>' + (props && '<w:pPr>' + props + '</w:pPr>') + inner + '</w:p>';
const control = (id, more, inner) => '<w:sdt><w:sdtPr><w:alias w:val="Control ' + id + '"/><w:id w:val="' + id + '"/>' + more + '</w:sdtPr><w:sdtContent>' + inner + '</w:sdtContent></w:sdt>';
const cell = (text, props = '') => '<w:tc><w:tcPr><w:tcW w:w="3000" w:type="dxa"/>' + props + '</w:tcPr>' + p(r(text)) + '</w:tc>';
const EDGE = '<w:tcBorders><w:top w:val="double" w:sz="6" w:space="0" w:color="FF0000"/></w:tcBorders>', DATA = '<w:dataBinding w:xpath="/a[1]/b[1]" w:storeItemID="{11111111-2222-3333-4444-555555555555}"/>';
const BOX = control(301, '<w:tag w:val="agree"/><w14:checkbox><w14:checked w14:val="0"/><w14:checkedState w14:val="2612" w14:font="MS Gothic"/><w14:uncheckedState w14:val="2610" w14:font="MS Gothic"/></w14:checkbox>', '<w:r><w:rPr><w:rFonts w:ascii="MS Gothic" w:hAnsi="MS Gothic"/></w:rPr><w:t>\u2610</w:t></w:r>');
const BODY = [
    p(r('Styled words', '<w:rFonts w:asciiTheme="minorHAnsi" w:cs="Arial"/><w:color w:val="112233" w:themeColor="accent1"/><w:spacing w:val="20"/><w:sz w:val="24"/><w:lang w:val="nb-NO"/>'),
        '<w:keepLines/><w:widowControl w:val="0"/><w:pBdr><w:top w:val="single" w:sz="4" w:space="1" w:color="00AA00"/></w:pBdr><w:tabs><w:tab w:val="right" w:pos="9000"/></w:tabs><w:spacing w:before="120" w:line="300" w:lineRule="exact"/><w:ind w:left="720" w:right="360"/><w:contextualSpacing/>'),
    p(r('Sign ') + '<w:r><w:sym w:font="Wingdings" w:char="F0FC"/></w:r>' + r(' of ') + '<w:r><w:ruby><w:rubyPr><w:rubyAlign w:val="center"/></w:rubyPr><w:rt>' + r('kan') + '</w:rt><w:rubyBase>' + r('\u6f22') + '</w:rubyBase></w:ruby></w:r>' + r(' end')),
    p(r('Agreed ') + BOX + r(' by all')),
    p(r('Number ') + '<w:fldSimple w:instr=" AUTHOR " w:dirty="true">' + r('Ann', '<w:b/><w:kern w:val="28"/>') + '</w:fldSimple>' + r(' wrote')),
    p('<w:hyperlink r:id="rIdLink" w:tooltip="A tip" w:history="1">' + r('A link') + '</w:hyperlink>' + r(' leads away')),
    p(r('Marked ') + '<w:customXml w:uri="urn:example" w:element="name">' + r('Acme') + '</w:customXml>' + r(' inline')),
    '<w:customXml w:uri="urn:example" w:element="part">' + p(r('In a part')) + '</w:customXml>',
    p(r('Seen ') + r('unseen', '<w:vanish/>') + r(' text')),
    p(r('Nested ') + control(302, '', r('outer ') + control(303, '', r('inner'))) + r(' there')),
    '<w:tbl><w:tblPr><w:tblW w:w="6000" w:type="dxa"/><w:tblInd w:w="100" w:type="dxa"/><w:tblCellMar><w:left w:w="50" w:type="dxa"/></w:tblCellMar></w:tblPr><w:tblGrid><w:gridCol w:w="3000"/><w:gridCol w:w="3000"/></w:tblGrid>'
        + '<w:tr><w:trPr><w:trHeight w:val="500"/></w:trPr>' + cell('Free', EDGE) + control(401, '', cell('Held')) + '</w:tr>'
        + '<w:bookmarkStart w:id="50" w:name="rows"/>' + control(402, '<w15:repeatingSection/>', control(403, '<w15:repeatingSectionItem/>', '<w:tr>' + cell('Again') + cell('and again') + '</w:tr>')) + '<w:bookmarkEnd w:id="50"/>'
        + '<w:tr>' + cell('Tall', '<w:vMerge w:val="restart"/>') + cell('one') + '</w:tr><w:tr>' + cell('', '<w:vMerge/>' + EDGE) + control(404, DATA, cell('Stored')) + '</w:tr></w:tbl>',
    p(r('Yours')),
];
const NAMES = { w: OPEN + 'wordprocessingml/2006/main', r: OPEN + 'officeDocument/2006/relationships', w14: 'http://schemas.microsoft.com/office/word/2010/wordml', w15: 'http://schemas.microsoft.com/office/word/2012/wordml', mc: OPEN + 'markup-compatibility/2006' };
const made = bro.zip.create();
made.add('[Content_Types].xml', HEAD + '<Types xmlns="' + OPEN + 'package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Override PartName="/word/document.xml" ContentType="' + WORD + 'document.main+xml"/><Override PartName="/word/styles.xml" ContentType="' + WORD + 'styles+xml"/></Types>');
const relations = (list) => HEAD + '<Relationships xmlns="' + OPEN + 'package/2006/relationships">' + list.map(([id, type, target, more]) => '<Relationship Id="' + id + '" Type="' + REL + type + '" Target="' + target + '"' + (more || '') + '/>').join('') + '</Relationships>';
made.add('_rels/.rels', relations([['rId1', 'officeDocument', 'word/document.xml']]));
made.add('word/_rels/document.xml.rels', relations([['rIdStyles', 'styles', 'styles.xml'], ['rIdLink', 'hyperlink', 'https://example.com/', ' TargetMode="External"']]));
made.add('word/styles.xml', HEAD + '<w:styles xmlns:w="' + NAMES.w + '"><w:style w:type="paragraph" w:default="1" w:styleId="Normal"><w:name w:val="Normal"/></w:style></w:styles>');
made.add('word/document.xml', HEAD + '<w:document' + Object.entries(NAMES).map(([k, v]) => ' xmlns:' + k + '="' + v + '"').join('') + ' mc:Ignorable="w14 w15"><w:body>' + BODY.join('') + '<w:sectPr><w:pgSz w:w="11906" w:h="16838"/></w:sectPr></w:body></w:document>');
const file = made.finish(), source = bro.zip.open(file), MAIN = /^word\/document\.xml$/;

const all = (list) => list.flatMap((b) => [b, ...all(b.blocks || []), ...(b.items || []).flatMap((i) => all(i.blocks)), ...(b.rows || []).flatMap((row) => row.cells.flatMap((c) => all(c.blocks)))]);
const runOf = (d, text) => all(d.blocks).flatMap((b) => b.runs || []).find((x) => (x.text || '').includes(text));
const blockOf = (d, text) => all(d.blocks).find((b) => (b.runs || []).some((x) => (x.text || '').includes(text)));
const tableOf = (d) => d.blocks.find((b) => b.type === 'table');
const write = (f, options) => {
    const d = bro.doc.read(file);
    f(d);
    return bro.zip.open(bro.doc.toBytes(d, options));
};
// Changes something; all but `but`, patterns of elements, stays, and `has` is there.
const edited = (what, f, but, has = [], options = undefined) => told.attempt(what, () => {
    const z = write(f, options), xml = z.text('word/document.xml');
    told.kept(what, source, z, but.map((e) => [MAIN, e]));
    for (const s of has) told.check(xml.includes(s), what, 'word/document.xml has no ' + s);
});
const word = (from, to) => (d) => {
    const run = runOf(d, from);
    if (!run) throw new Error("no run says '" + from + "'");
    run.text = run.text.replace(from, to);
};
const says = (text) => new RegExp('says "[^"]*' + text);

edited('unchanged', () => {}, []);

// ---- one word beside each ----
for (const [from, to] of [['Styled', 'Other'], ['Sign', 'Token'], ['by all', 'by some'], ['wrote', 'signed'], ['leads', 'goes'], ['inline', 'in line'], ['Acme', 'Other'], ['In a part', 'In one'], [' there', ' here'], ['Free', 'Loose'], ['Held', 'Kept'], ['and again', 'once more'], ['Tall', 'High']])
    edited("'" + from + "' to '" + to + "'", word(from, to), [says(from)], [to]);

// ---- looks ----
edited('another colour', (d) => { runOf(d, 'Styled').color = '#FF0000'; }, [/w:color w:themeColor="accent1"/], ['<w:color w:val="FF0000"/>']);
edited('bold', (d) => { runOf(d, 'Styled').bold = true; }, [], ['<w:b/>']);
edited('centred', (d) => { blockOf(d, 'Styled').align = 'center'; }, [], ['<w:jc w:val="center"/>']);
edited('more room before', (d) => { blockOf(d, 'Styled').before = 12; }, [/w:pPr\/w:spacing/], ['w:before="240"', 'w:line="300"', 'w:lineRule="exact"']);
edited('further in', (d) => { blockOf(d, 'Styled').indent = 72; }, [/w:pPr\/w:ind/], ['w:left="1440"', 'w:right="360"']);
edited('a cell filled', (d) => { tableOf(d).rows[0].cells[0].fill = '#EEEEEE'; }, [], ['w:fill="EEEEEE"']);
edited('a table centred', (d) => { tableOf(d).align = 'center'; }, [], ['<w:jc w:val="center"/>']);
edited('a row that is repeated', (d) => { tableOf(d).rows[0].header = true; }, [], ['<w:tblHeader/>']);

// ---- controls ----
edited('a box ticked', (d) => { all(d.blocks).flatMap((b) => b.runs || []).find((x) => x.check === false).check = true; }, [/w14:checked w14:val="0"/, says('\u2610')], ['w14:checked w14:val="1"', '\u2612']);
told.refused('a cell bound to data', /unbind/, () => write(word('Stored', 'Other')));
edited('a cell no longer bound', word('Stored', 'Other'), [says('Stored'), /w:dataBinding/], ['Other'], { unbind: true });

// ---- what would be lost ----
told.refused('text beside hidden text', /hidden text.*drop/, () => write(word('Seen', 'Shown')));
edited('hidden text let go', word('Seen', 'Shown'), [says('Seen'), says('unseen'), says(' text'), /w:vanish/, /w:p\/w:r$/, /w:r\/w:rPr$/], ['Shown'], { drop: true });
told.refused('text around a control in a control', /inside another.*drop/, () => write(word('outer', 'Outer')));
told.check(told.attempt('taking a block away', () => write((d) => { d.blocks.splice(d.blocks.indexOf(blockOf(d, 'Seen')), 1); }).text('word/document.xml').includes('Yours')), 'taking a block away', 'the others are gone');
edited('the last word', word('Yours', 'Ours'), [says('Yours')], ['Ours']);
told.done();
