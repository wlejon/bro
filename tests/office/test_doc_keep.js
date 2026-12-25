// bro.doc: a file made by hand, with what the blocks do not say in it. One word is
// changed; the rest is as it was, and a change that would break something is refused.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const refused = (f, pattern, what) => {
    let why = null;
    try { f(); } catch (e) { why = e.message; }
    assert(why !== null && pattern.test(why), what + ' is refused: ' + why);
};
const HEAD = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n', OPEN = 'http://schemas.openxmlformats.org/', MS = 'http://schemas.microsoft.com/office/';
const REL = OPEN + 'officeDocument/2006/relationships/', WORD = 'application/vnd.openxmlformats-officedocument.wordprocessingml.', STORE = '{11111111-2222-3333-4444-555555555555}';
const PNG = Uint8Array.from(atob('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg=='), (c) => c.charCodeAt(0));
const t = (text) => '<w:r><w:t xml:space="preserve">' + text + '</w:t></w:r>', p = (inner) => '<w:p>' + inner + '</w:p>';
const mark = (type, more) => '<w:r><w:fldChar w:fldCharType="' + type + '"' + (more || '/>') + '</w:r>', instr = (text) => '<w:r><w:instrText xml:space="preserve"> ' + text + ' </w:instrText></w:r>';
const by = (id) => ' w:id="' + id + '" w:author="Ann" w:date="2026-01-02T03:04:05Z"';

// ---- the file ----
const BINDING = '<w:dataBinding w:prefixMappings="xmlns:c=\'urn:example:contract\'" w:xpath="/c:contract[1]/c:client[1]" w:storeItemID="' + STORE + '"/>';
const BOUND = '<w:sdt><w:sdtPr><w:alias w:val="Client"/><w:tag w:val="client"/><w:id w:val="101"/>' + BINDING + '<w:text/></w:sdtPr><w:sdtContent>' + t('Acme') + '</w:sdtContent></w:sdt>';
const CLAUSE = '<w:sdtPr><w:alias w:val="Clause"/><w:id w:val="102"/><w:lock w:val="sdtLocked"/></w:sdtPr>';
const DIRTY = mark('begin', ' w:dirty="true"/>'), FORM = mark('begin', '><w:ffData><w:name w:val="Place"/><w:enabled/><w:textInput><w:default w:val="Oslo"/></w:textInput></w:ffData></w:fldChar>');
const OBJECT = '<w:r><w:object w:dxaOrig="1440" w:dyaOrig="1440"><v:shape id="_x0000_i1025" style="width:72pt;height:72pt" o:ole=""><v:imagedata r:id="rIdPicture" o:title=""/></v:shape>'
    + '<o:OLEObject Type="Embed" ProgID="Package" ShapeID="_x0000_i1025" DrawAspect="Icon" ObjectID="_1234567890" r:id="rIdObject"/></w:object></w:r>';
const SMART = '<w:r><w:drawing><wp:inline distT="0" distB="0" distL="0" distR="0"><wp:extent cx="3000000" cy="2000000"/><wp:docPr id="7" name="Diagram 7"/><wp:cNvGraphicFramePr/>'
    + '<a:graphic><a:graphicData uri="' + OPEN + 'drawingml/2006/diagram"><dgm:relIds r:dm="rIdData" r:lo="rIdLayout" r:qs="rIdStyle" r:cs="rIdColors"/></a:graphicData></a:graphic></wp:inline></w:drawing></w:r>';
const ASKED = '<w:commentRangeStart w:id="0"/><w:commentRangeStart w:id="1"/><w:r><w:t>Ten days</w:t></w:r><w:commentRangeEnd w:id="0"/><w:r><w:commentReference w:id="0"/></w:r><w:commentRangeEnd w:id="1"/><w:r><w:commentReference w:id="1"/></w:r>';
const FROM = '<w:moveFromRangeStart' + by(20) + ' w:name="move1"/><w:moveFrom' + by(21) + '>' + t('Wandering. ') + '</w:moveFrom><w:moveFromRangeEnd w:id="20"/>';
const TO = '<w:moveToRangeStart' + by(22) + ' w:name="move1"/><w:moveTo' + by(23) + '>' + t('Wandering. ') + '</w:moveTo><w:moveToRangeEnd w:id="22"/>';
const row = (props, text) => '<w:tr>' + props + '<w:tc><w:tcPr><w:tcW w:w="4000" w:type="dxa"/></w:tcPr>' + p(t(text)) + '</w:tc></w:tr>';
const BODY = {
    first: p(t('Dear reader')),
    bound: p(t('Client: ') + BOUND + t(' of Oslo')),
    clause: '<w:sdt>' + CLAUSE + '<w:sdtContent>' + p(t('A clause')) + '</w:sdtContent></w:sdt>',
    dirty: p(t('Due ') + DIRTY + instr('DOCPROPERTY Due') + mark('separate') + t('Monday') + mark('end') + t(' at noon')),
    form: p(t('Place ') + FORM + instr('FORMTEXT') + mark('separate') + t('Bergen') + mark('end') + t(' only')),
    object: p(t('Attached ') + OBJECT + t(' here')),
    smart: p(SMART + t('A diagram')),
    asked: p(ASKED + t(' at most')),
    from: p(t('Start. ') + FROM + t('Middle.')),
    to: p(t('Later. ') + TO + t('End.')),
    table: '<w:tbl><w:tblPr><w:tblW w:w="0" w:type="auto"/></w:tblPr><w:tblGrid><w:gridCol w:w="4000"/></w:tblGrid>' + row('', 'Stays') + row('<w:trPr><w:ins' + by(30) + '/></w:trPr>', 'Comes') + row('<w:trPr><w:del' + by(31) + '/></w:trPr>', 'Goes') + '</w:tbl>',
    last: p(t('Yours')),
};
const SECTION = '<w:sectPr><w:pgSz w:w="11906" w:h="16838"/><w:pgMar w:top="1440" w:right="1440" w:bottom="1440" w:left="1440" w:header="708" w:footer="708" w:gutter="0"/></w:sectPr>';
const NAMES = { w: OPEN + 'wordprocessingml/2006/main', r: OPEN + 'officeDocument/2006/relationships', a: OPEN + 'drawingml/2006/main', wp: OPEN + 'drawingml/2006/wordprocessingDrawing', dgm: OPEN + 'drawingml/2006/diagram', v: 'urn:schemas-microsoft-com:vml', o: 'urn:schemas-microsoft-com:office:office' };
const W = ' xmlns:w="' + NAMES.w + '"', W15 = ' xmlns:w15="' + MS + 'word/2012/wordml"', W14 = ' xmlns:w14="' + MS + 'word/2010/wordml"';
const note = (id, para, text, author) => '<w:comment w:id="' + id + '" w:author="' + author + '" w:date="2026-01-02T03:04:05Z" w:initials="A"><w:p w14:paraId="' + para + '">' + t(text) + '</w:p></w:comment>';
const diagram = (name) => HEAD + '<dgm:' + name + ' xmlns:dgm="' + NAMES.dgm + '" xmlns:a="' + NAMES.a + '"><!-- as it was --></dgm:' + name + '>';
const DIAGRAM = 'application/vnd.openxmlformats-officedocument.drawingml.diagram';
const PARTS = [  // name, content, type, and what relates it to the document
    ['word/styles.xml', HEAD + '<w:styles' + W + '><w:style w:type="paragraph" w:default="1" w:styleId="Normal"><w:name w:val="Normal"/></w:style></w:styles>', WORD + 'styles+xml', 'rIdStyles', REL + 'styles'],
    ['word/comments.xml', HEAD + '<w:comments' + W + W14 + '>' + note(0, '00000A01', 'Why ten?', 'Ann') + note(1, '00000A02', 'As agreed', 'Bob') + '</w:comments>', WORD + 'comments+xml', 'rIdComments', REL + 'comments'],
    ['word/commentsExtended.xml', HEAD + '<w15:commentsEx' + W15 + '><w15:commentEx w15:paraId="00000A01" w15:done="1"/><w15:commentEx w15:paraId="00000A02" w15:paraIdParent="00000A01" w15:done="1"/></w15:commentsEx>', WORD + 'commentsExtended+xml', 'rIdExtended', MS.replace('/office/', '/office/2011/relationships/') + 'commentsExtended'],
    ['word/people.xml', HEAD + '<w15:people' + W15 + '><w15:person w15:author="Ann"/></w15:people>', WORD + 'people+xml', 'rIdPeople', MS.replace('/office/', '/office/2011/relationships/') + 'people'],
    ['word/embeddings/oleObject1.bin', Uint8Array.from([1, 2, 3, 0, 255]), 'application/vnd.openxmlformats-officedocument.oleObject', 'rIdObject', REL + 'oleObject'],
    ['word/media/image1.png', PNG, 'image/png', 'rIdPicture', REL + 'image'],
    ['word/diagrams/data1.xml', diagram('dataModel'), DIAGRAM + 'Data+xml', 'rIdData', REL + 'diagramData'],
    ['word/diagrams/layout1.xml', diagram('layoutDef'), DIAGRAM + 'Layout+xml', 'rIdLayout', REL + 'diagramLayout'],
    ['word/diagrams/quickStyle1.xml', diagram('styleDef'), DIAGRAM + 'Style+xml', 'rIdStyle', REL + 'diagramQuickStyle'],
    ['word/diagrams/colors1.xml', diagram('colorsDef'), DIAGRAM + 'Colors+xml', 'rIdColors', REL + 'diagramColors'],
    ['customXml/item1.xml', '<c:contract xmlns:c="urn:example:contract"><c:client>Acme</c:client></c:contract>', 'application/xml', 'rIdStore', REL + 'customXml'],
    ['customXml/itemProps1.xml', HEAD + '<ds:datastoreItem ds:itemID="' + STORE + '" xmlns:ds="' + OPEN + 'officeDocument/2006/customXml"/>', 'application/vnd.openxmlformats-officedocument.customXmlProperties+xml'],
];
const relations = (list) => HEAD + '<Relationships xmlns="' + OPEN + 'package/2006/relationships">' + list.map(([id, type, target]) => '<Relationship Id="' + id + '" Type="' + type + '" Target="' + target + '"/>').join('') + '</Relationships>';
const made = bro.zip.create();
made.add('[Content_Types].xml', HEAD + '<Types xmlns="' + OPEN + 'package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/>'
    + [['word/document.xml', '', WORD + 'document.main+xml'], ...PARTS].map(([name, , type]) => '<Override PartName="/' + name + '" ContentType="' + type + '"/>').join('') + '</Types>');
made.add('_rels/.rels', relations([['rId1', REL + 'officeDocument', 'word/document.xml']]));
made.add('word/document.xml', HEAD + '<w:document' + Object.entries(NAMES).map(([k, v]) => ' xmlns:' + k + '="' + v + '"').join('') + '><w:body>' + Object.values(BODY).join('') + SECTION + '</w:body></w:document>');
made.add('word/_rels/document.xml.rels', relations(PARTS.filter((x) => x[3]).map(([name, , , id, type]) => [id, type, '/' + name])));
made.add('customXml/_rels/item1.xml.rels', relations([['rId1', REL + 'customXmlProps', 'itemProps1.xml']]));
for (const [name, content] of PARTS) made.add(name, content);
const file = made.finish();

// ---- one word ----
const all = (list) => list.flatMap((b) => [b, ...all(b.blocks || []), ...(b.items || []).flatMap((i) => all(i.blocks)), ...(b.rows || []).flatMap((r) => r.cells.flatMap((c) => all(c.blocks)))]);
const changed = (from, to, options) => {
    const d = bro.doc.read(file, options), run = all(d.blocks).flatMap((b) => b.runs || []).find((r) => (r.text || '').includes(from));
    assert(run, "a run with '" + from + "'");
    run.text = run.text.replace(from, to);
    return bro.zip.open(bro.doc.toBytes(d));
};
const xmlOf = (z) => z.text('word/document.xml');
const source = bro.zip.open(file);
const rest = (z, except, what) => {
    const xml = xmlOf(z);
    assert(!new DOMParser().parseFromString(xml, 'application/xml').querySelector('parsererror'), what + ': well formed');
    for (const k in BODY) if (!except.includes(k)) assert(xml.includes(BODY[k]), what + ': ' + k + ' is as it was');
    for (const [name] of PARTS) eq([...z.read(name)], [...source.read(name)], what + ': ' + name);
    for (const [, , , id, type] of PARTS) if (id) assert(new RegExp('Id="' + id + '" Type="' + type).test(z.text('word/_rels/document.xml.rels')), what + ': ' + id + ' leads to it');
};
rest(bro.zip.open(bro.doc.toBytes(bro.doc.read(file))), [], 'unchanged');
let z = changed('reader', 'writer');
rest(z, ['first'], 'one word');
assert(xmlOf(z).includes('Dear writer'), 'which is there');

// ---- a word beside each ----
for (const [key, from, to, stays] of [
    ['bound', 'Oslo', 'Bergen', [BOUND]], ['clause', 'A clause', 'Our clause', [CLAUSE]], ['dirty', 'noon', 'one', ['w:dirty="true"', ' DOCPROPERTY Due ', 'Monday']],
    ['form', 'only', 'alone', [FORM, ' FORMTEXT ', 'Bergen']], ['object', 'here', 'there', [OBJECT]], ['smart', 'A diagram', 'The diagram', [SMART]], ['asked', 'at most', 'at least', [ASKED]],
]) {
    z = changed(from, to);
    rest(z, [key], key);
    assert(xmlOf(z).includes(to), key + ': the word');
    for (const s of stays) assert(xmlOf(z).includes(s), key + ' keeps ' + s);
}
assert(/<w:sdtContent>(?:(?!<\/w:sdtContent>)[\s\S])*Our clause/.test(xmlOf(changed('A clause', 'Our clause'))), 'a clause is changed inside its control');

// Its text is the store's, which Word would put back.
refused(() => changed('Acme', 'Other'), /bound|store/i, 'text bound to data');

// ---- tracked changes ----
for (const [key, from] of [['from', 'Start'], ['to', 'Later'], ['table', 'Stays']]) {
    refused(() => changed(from, 'New'), /changes: true/, key + ', read without its changes');
    rest(changed(from, 'New', { changes: true }), [key], key);
    rest(changed(from, 'New', { changes: false }), [key], key + ' accepted');
}
z = changed('Start', 'New', { changes: true });
assert(/<w:moveFromRangeStart\b[^>]*w:name="move1"/.test(xmlOf(z)) && /<w:moveFrom\b[^>]*w:author="Ann"/.test(xmlOf(z)), 'a move keeps its halves');
z = changed('Stays', 'New', { changes: true });
assert(xmlOf(z).includes('<w:ins' + by(30) + '/>') && xmlOf(z).includes('<w:del' + by(31) + '/>') && xmlOf(z).includes('Goes'), 'rows that come and go');
z = changed('Stays', 'New', { changes: false });
assert(!xmlOf(z).includes('Goes'), 'accepted when asked for');

const d = bro.doc.read(file);
eq([d.comments.length, d.comments[0].done, d.comments[0].replies.map((r) => r.text)], [1, true, ['As agreed']], 'the thread');
console.log('bro.doc keeps ok');
