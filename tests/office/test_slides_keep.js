// bro.slides: slides made by hand, with animations and a transition the names of
// bro.slides do not cover, a film, a field, a formula and SmartArt, a chart and notes,
// on an edited master, in sections. What is changed is new; the rest is as it was.
const { report } = require('./keep_report.js');
const r = report('bro.slides keeps');
const OPEN = 'http://schemas.openxmlformats.org/', MS = 'http://schemas.microsoft.com/office/', REL = OPEN + 'officeDocument/2006/relationships/', HEAD = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n';
const PNG = Uint8Array.from(atob('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg=='), (c) => c.charCodeAt(0)), FILM = Uint8Array.from([0, 0, 0, 24, 102, 116, 121, 112, 255, 1]);

// ---- the file ----
const run = (text) => '<a:r><a:rPr lang="en-US" dirty="0"/><a:t>' + text + '</a:t></a:r>', shape = (id, name, inner, props) => '<p:sp><p:nvSpPr><p:cNvPr id="' + id + '" name="' + name + '"/><p:cNvSpPr/><p:nvPr/></p:nvSpPr><p:spPr>'
    + (props || '<a:xfrm><a:off x="914400" y="914400"/><a:ext cx="1828800" cy="914400"/></a:xfrm><a:prstGeom prst="rect"><a:avLst/></a:prstGeom>') + '</p:spPr><p:txBody><a:bodyPr/><a:lstStyle/>' + inner + '</p:txBody></p:sp>';
const FIELD = '<a:fld id="{B6F15528-21DE-4FAA-801E-634DDDAF4B2B}" type="slidenum"><a:rPr lang="en-US"/><a:t>1</a:t></a:fld>';
const FORMULA = '<mc:AlternateContent xmlns:mc="' + OPEN + 'markup-compatibility/2006" xmlns:a14="' + MS + 'drawing/2010/main"><mc:Choice Requires="a14"><a14:m><m:oMath xmlns:m="' + OPEN + 'officeDocument/2006/math"><m:r><m:t>x</m:t></m:r></m:oMath></a14:m></mc:Choice><mc:Fallback><a:r><a:t> </a:t></a:r></mc:Fallback></mc:AlternateContent>';
const TITLE = '<p:sp><p:nvSpPr><p:cNvPr id="8" name="Title"/><p:cNvSpPr><a:spLocks noGrp="1"/></p:cNvSpPr><p:nvPr><p:ph type="title"/></p:nvPr></p:nvSpPr><p:spPr/><p:txBody><a:bodyPr/><a:lstStyle/><a:p>' + run('Our ') + '<a:r><a:rPr lang="en-US" b="1"><a:solidFill><a:schemeClr val="accent2"/></a:solidFill></a:rPr><a:t>best</a:t></a:r><a:br><a:rPr lang="en-US"/></a:br>' + run('year') + '</a:p></p:txBody></p:sp>';
const SHAPES = {
    title: TITLE,
    word: shape(2, 'Word', '<a:p>' + run('Look here') + '</a:p>'),
    lines: shape(3, 'Lines', '<a:p>' + run('First') + '</a:p><a:p>' + run('Second') + '</a:p><a:p>' + run('Third') + '</a:p>'),
    field: shape(4, 'Number', '<a:p>' + run('Page ') + FIELD + run(' of many') + '</a:p>'),
    formula: shape(5, 'Formula', '<a:p>' + run('Where ') + FORMULA + run(' is') + '</a:p>'),
    film: '<p:pic><p:nvPicPr><p:cNvPr id="6" name="Film"><a:hlinkClick r:id="" action="ppaction://media"/></p:cNvPr><p:cNvPicPr><a:picLocks noChangeAspect="1"/></p:cNvPicPr><p:nvPr><a:videoFile r:link="rIdVideo"/><p:extLst><p:ext uri="{DAA4B4D4-6D71-4841-9C94-3DE7FCFB9230}"><p14:media xmlns:p14="' + MS
        + 'powerpoint/2010/main" r:embed="rIdMedia"/></p:ext></p:extLst></p:nvPr></p:nvPicPr><p:blipFill><a:blip r:embed="rIdPoster"/><a:stretch><a:fillRect/></a:stretch></p:blipFill><p:spPr><a:xfrm><a:off x="4572000" y="914400"/><a:ext cx="3657600" cy="2057400"/></a:xfrm><a:prstGeom prst="rect"><a:avLst/></a:prstGeom></p:spPr></p:pic>',
    smart: '<p:graphicFrame><p:nvGraphicFramePr><p:cNvPr id="7" name="Diagram"/><p:cNvGraphicFramePr/><p:nvPr/></p:nvGraphicFramePr><p:xfrm><a:off x="0" y="0"/><a:ext cx="914400" cy="914400"/></p:xfrm><a:graphic><a:graphicData uri="' + OPEN + 'drawingml/2006/diagram"><dgm:relIds xmlns:dgm="' + OPEN
        + 'drawingml/2006/diagram" r:dm="rIdData" r:lo="rIdLayout" r:qs="rIdStyle" r:cs="rIdColors"/></a:graphicData></a:graphic></p:graphicFrame>',
};
const TURN = '<mc:AlternateContent xmlns:mc="' + OPEN + 'markup-compatibility/2006"><mc:Choice xmlns:p14="' + MS + 'powerpoint/2010/main" Requires="p14"><p:transition spd="slow" p14:dur="1400"><p14:ripple/></p:transition></mc:Choice><mc:Fallback><p:transition spd="slow"><p:fade/></p:transition></mc:Fallback></mc:AlternateContent>';
const target = (id, line) => '<p:tgtEl><p:spTgt spid="' + id + '"' + (line === undefined ? '/>' : '><p:txEl><p:pRg st="' + line + '" end="' + line + '"/></p:txEl></p:spTgt>') + '</p:tgtEl>';
let ids = 2;
const effect = (attrs, inner) => '<p:par><p:cTn id="' + ++ids + '" fill="hold"><p:stCondLst><p:cond delay="indefinite"/></p:stCondLst><p:childTnLst><p:par><p:cTn id="' + ++ids + '" fill="hold"><p:stCondLst><p:cond delay="0"/></p:stCondLst><p:childTnLst><p:par><p:cTn id="' + ++ids + '" ' + attrs
    + ' fill="hold" nodeType="clickEffect"><p:stCondLst><p:cond delay="0"/></p:stCondLst><p:childTnLst>' + inner(++ids) + '</p:childTnLst></p:cTn></p:par></p:childTnLst></p:cTn></p:par></p:childTnLst></p:cTn></p:par>';
const path = effect('presetID="35" presetClass="path" presetSubtype="0" accel="50000" decel="50000"', (id) => '<p:animMotion origin="layout" path="M 0 0 L 0.25 0 E" pathEditMode="relative" ptsTypes="AA"><p:cBhvr><p:cTn id="' + id + '" dur="2000" fill="hold"/>' + target(2) + '<p:attrNameLst><p:attrName>ppt_x</p:attrName><p:attrName>ppt_y</p:attrName></p:attrNameLst></p:cBhvr></p:animMotion>');
const lines = [0, 1, 2].map((n) => effect('presetID="1" presetClass="entr" presetSubtype="0" grpId="0"', (id) => '<p:set><p:cBhvr><p:cTn id="' + id + '" dur="1" fill="hold"><p:stCondLst><p:cond delay="0"/></p:stCondLst></p:cTn>' + target(3, n) + '<p:attrNameLst><p:attrName>style.visibility</p:attrName></p:attrNameLst></p:cBhvr><p:to><p:strVal val="visible"/></p:to></p:set>'));
const TIMING = '<p:timing><p:tnLst><p:par><p:cTn id="1" dur="indefinite" restart="never" nodeType="tmRoot"><p:childTnLst><p:seq concurrent="1" nextAc="seek"><p:cTn id="2" dur="indefinite" nodeType="mainSeq"><p:childTnLst>' + path + lines.join('')
    + '</p:childTnLst></p:cTn><p:prevCondLst><p:cond evt="onPrev" delay="0"><p:tgtEl><p:sldTgt/></p:tgtEl></p:cond></p:prevCondLst><p:nextCondLst><p:cond evt="onNext" delay="0"><p:tgtEl><p:sldTgt/></p:tgtEl></p:cond></p:nextCondLst></p:seq>'
    + '<p:video><p:cMediaNode vol="80000"><p:cTn id="' + ++ids + '" fill="hold" display="0"><p:stCondLst><p:cond delay="indefinite"/></p:stCondLst></p:cTn>' + target(6) + '</p:cMediaNode></p:video></p:childTnLst></p:cTn></p:par></p:tnLst><p:bldLst><p:bldP spid="3" grpId="0" build="p"/></p:bldLst></p:timing>';
const SLIDE = HEAD + '<p:sld xmlns:a="' + OPEN + 'drawingml/2006/main" xmlns:r="' + OPEN + 'officeDocument/2006/relationships" xmlns:p="' + OPEN + 'presentationml/2006/main"><p:cSld><p:spTree><p:nvGrpSpPr><p:cNvPr id="1" name=""/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr/>'
    + Object.values(SHAPES).join('') + '</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr>' + TURN + TIMING + '</p:sld>';
const chart = { chart: { type: 'column', title: 'Sales', data: [['', '2025'], ['Tea', 4], ['Cake', 7]] }, x: 7, y: 1.8, w: 5, h: 4, name: 'Sales' };
const first = bro.zip.open(bro.slides.toBytes([{ title: 'Replaced' }, { title: 'Next', notes: 'Say this', items: [chart] }, { title: 'Last' }], { properties: { title: 'Deck', creator: 'Ann' } })), made = bro.zip.create();
const MASTER = '<!-- by the company --><p:clrMap ', SLIDE1 = 'ppt/slides/slide1.xml', RELS1 = 'ppt/slides/_rels/slide1.xml.rels', MAIN = 'ppt/presentation.xml';
const DIAGRAM = 'application/vnd.openxmlformats-officedocument.drawingml.diagram';
const MORE = [  // name, content, type, id, relationship
    ['ppt/media/media1.mp4', FILM, 'video/mp4', 'rIdVideo', REL + 'video'], ['ppt/media/poster1.png', PNG, 'image/png', 'rIdPoster', REL + 'image'],
    ...[['data1', 'dataModel', 'Data', 'rIdData', 'Data'], ['layout1', 'layoutDef', 'Layout', 'rIdLayout', 'Layout'], ['quickStyle1', 'styleDef', 'Style', 'rIdStyle', 'QuickStyle'], ['colors1', 'colorsDef', 'Colors', 'rIdColors', 'Colors']]
        .map(([name, root, type, id, relation]) => ['ppt/diagrams/' + name + '.xml', HEAD + '<dgm:' + root + ' xmlns:dgm="' + OPEN + 'drawingml/2006/diagram" title="theirs"/>', DIAGRAM + type + '+xml', id, REL + 'diagram' + relation]),
    ['docMetadata/LabelInfo.xml', '<clbl:labelList xmlns:clbl="' + MS + '2020/mipLabelMetadata"><clbl:label id="{11111111-2222-3333-4444-555555555555}" enabled="1" method="Standard"/></clbl:labelList>', 'application/vnd.ms-office.classificationlabels+xml'],
];
const entries = [...first.text(MAIN).matchAll(/<p:sldId id="(\d+)" r:id="(\w+)"\/>/g)].map((m) => [m[1], m[2]]);
const SHOWS = '<p:custShowLst><p:custShow name="Short" id="0"><p:sldLst><p:sld r:id="' + entries[0][1] + '"/><p:sld r:id="' + entries[2][1] + '"/></p:sldLst></p:custShow></p:custShowLst>';
const section = (name, n, list) => '<p14:section name="' + name + '" id="{00000000-0000-0000-0000-00000000000' + n + '}"><p14:sldIdLst>' + list.map((id) => '<p14:sldId id="' + id + '"/>').join('') + '</p14:sldIdLst></p14:section>';
const SECTIONS = '<p:extLst><p:ext uri="{521415D9-36F7-43E2-AB2F-B90AF26B5E84}"><p14:sectionLst xmlns:p14="' + MS + 'powerpoint/2010/main">' + section('Start', 1, [entries[0][0]]) + section('End', 2, [entries[1][0], entries[2][0]]) + '</p14:sectionLst></p:ext></p:extLst>';
for (const n of first.names()) {
    let x = /\.(xml|rels)$/.test(n) ? first.text(n) : first.read(n);
    if (n === SLIDE1) x = SLIDE;
    if (n === RELS1) x = x.replace('</Relationships>', MORE.filter((m) => m[3]).map(([name, , , id, type]) => '<Relationship Id="' + id + '" Type="' + type + '" Target="../' + name.slice(4) + '"/>').join('') + '<Relationship Id="rIdMedia" Type="http://schemas.microsoft.com/office/2007/relationships/media" Target="../media/media1.mp4"/></Relationships>');
    if (n === '[Content_Types].xml') x = x.replace('</Types>', MORE.map(([name, , type]) => '<Override PartName="/' + name + '" ContentType="' + type + '"/>').join('') + '</Types>');
    if (n === '_rels/.rels') x = x.replace('</Relationships>', '<Relationship Id="rIdLabel" Type="http://schemas.microsoft.com/office/2020/02/relationships/classificationlabels" Target="docMetadata/LabelInfo.xml"/></Relationships>');
    if (n === MAIN) x = x.replace('</p:presentation>', SHOWS + SECTIONS + '</p:presentation>');
    if (n === 'docProps/app.xml') x = x.replace('</Properties>', '<Company>Acme</Company></Properties>');
    if (n === 'docProps/core.xml') x = x.replace('</cp:coreProperties>', '<cp:category>Plans</cp:category></cp:coreProperties>');
    if (n === 'ppt/slideMasters/slideMaster1.xml') x = x.replace('<p:clrMap ', MASTER);
    if (n === 'ppt/slideLayouts/slideLayout2.xml') x = x.replace('</p:cSld>', '</p:cSld><!-- theirs -->');
    made.add(n, x);
}
for (const [name, content] of MORE) made.add(name, content);
const file = made.finish(), source = bro.zip.open(file);
r.sound('the file as made', source);
r.check(source.text('ppt/slideMasters/slideMaster1.xml').includes(MASTER) && source.text(MAIN).includes('custShowLst'), 'the file as made', 'lacks what was put in');

// ---- one change at a time ----
const DATES = [/^docProps\/core\.xml$/, /dcterms:(created|modified)/];
const itemOf = (deck, name) => deck.slides[0].items.find((x) => x.name === name);
const changed = (change) => {
    const deck = bro.slides.read(file);
    change(deck);
    return bro.zip.open(bro.slides.toBytes(deck));
};
// A word of an item's text, however it is read: a string, or paragraphs of runs.
const word = (name, from, to) => (deck) => {
    const item = itemOf(deck, name), swap = (v) => typeof v === 'string' ? v.replace(from, to) : Array.isArray(v) ? v.map(swap) : { ...v, ...(v.runs ? { runs: v.runs.map(swap) } : { text: swap(v.text) }) };
    if (!JSON.stringify(item.text).includes(from)) throw new Error(name + " does not say '" + from + "'");
    item.text = swap(item.text);
};
// `but`: the shapes that change, as XML and element by element.
const rest = (what, z, but = {}) => {
    const xml = z.text(SLIDE1), { shapes = [], timing, more = [], parts = [] } = but;
    r.kept(what, source, z, [DATES, ...parts, ...more.map((e) => [/^ppt\/slides\/slide1\.xml$/, e])]);
    for (const k in SHAPES) if (!shapes.includes(k)) r.check(xml.includes(SHAPES[k]), what, 'the shape ' + k + ' is not byte for byte as it was');
    if (!timing) r.check(xml.includes(TIMING), what, 'the animations are not byte for byte as they were');
    r.check(xml.includes(TURN), what, 'the transition is not byte for byte as it was');
    for (const n of source.names()) if (/^ppt\/(slide(Master|Layout)s|theme|charts|diagrams|notesSlides)\/[^/]+$/.test(n) && z.has(n) && !parts.some(([p]) => p.test(n))) r.check(z.text(n) === source.text(n), what, n + ' is not byte for byte as it was');
};
const said = (text) => new RegExp('a:t says "' + text + '"');
r.attempt('unchanged', () => rest('unchanged', changed(() => {})));
r.attempt('one word', () => {
    const z = changed(word('Word', 'here', 'there'));
    rest('one word', z, { shapes: ['word'], more: [said('Look here')] });
    r.check(z.text(SLIDE1).includes('<a:rPr lang="en-US" dirty="0"/><a:t>Look there</a:t>'), 'one word', 'is not there, or looks different');
});
r.attempt('a line that is animated', () => rest('a line that is animated', changed(word('Lines', 'Second', 'Other')), { shapes: ['lines'], more: [said('Second')] }));
r.attempt('beside a field', () => {
    const z = changed(word('Number', 'many', 'few'));
    rest('beside a field', z, { shapes: ['field'], more: [said(' of many')] });
    r.check(z.text(SLIDE1).includes(FIELD), 'beside a field', 'the number of the slide is no field any more');
});
r.attempt('beside a formula', () => {
    const z = changed(word('Formula', 'Where', 'With'));
    rest('beside a formula', z, { shapes: ['formula'], more: [said('Where ')] });
    r.check(z.text(SLIDE1).includes(run('With ') + FORMULA + run(' is')), 'beside a formula', 'the formula is not between its words');
});
r.attempt('a string in place of a text', () => {
    const z = changed((deck) => { itemOf(deck, 'Formula').text = 'Where was'; });
    rest('a string in place of a text', z, { shapes: ['formula'], more: [said(' is')] });
    r.check(z.text(SLIDE1).includes(run('Where ') + FORMULA) && z.text(SLIDE1).includes('was</a:t>'), 'a string in place of a text', 'the formula or the word is not there');
});
r.refused('new paragraphs in place of a formula', /formula/i, () => changed((deck) => { itemOf(deck, 'Formula').text = [{ runs: ['New'] }]; }));
r.attempt('a word of the title', () => {
    const z = changed((deck) => { deck.slides[0].title = deck.slides[0].title.replace('year', 'decade'); });
    rest('a word of the title', z, { shapes: ['title'], more: [said('year')] });
});
r.attempt('a run made bold', () => {
    const z = changed((deck) => { itemOf(deck, 'Number').text[0].runs[0].bold = true; });
    rest('a run made bold', z, { shapes: ['field'], more: [/a:rPr dirty="0" lang="en-US"$/] });
    r.check(/<a:rPr lang="en-US" dirty="0" b="1"\/><a:t>Page /.test(z.text(SLIDE1)) && z.text(SLIDE1).includes(FIELD), 'a run made bold', 'has lost its language, or the field beside it');
});

// ---- changes that reach the rest ----
r.attempt('a film moved', () => {
    const z = changed((deck) => { itemOf(deck, 'Film').x += 1; });
    rest('a film moved', z, { shapes: ['film'], more: [/p:pic\/p:spPr\/a:xfrm\/a:off/] });
});
r.attempt('without the film', () => {
    const xml = changed((deck) => { deck.slides[0].items = deck.slides[0].items.filter((x) => x.name !== 'Film'); }).text(SLIDE1);
    r.check(!xml.includes('spid="6"'), 'without the film', 'what plays it is still there');
    r.check(xml.includes(path) && lines.every((x) => xml.includes(x)), 'without the film', 'other animations went too');
    for (const k in SHAPES) if (k !== 'film') r.check(xml.includes(SHAPES[k]), 'without the film', 'the shape ' + k + ' is not as it was');
});
r.attempt('one line fewer', () => {
    const xml = changed((deck) => { itemOf(deck, 'Lines').text = itemOf(deck, 'Lines').text.slice(1); }).text(SLIDE1), at = [...xml.matchAll(/<p:pRg st="(\d)" end="(\d)"\/>/g)].map((m) => m[1] + m[2]);
    r.equal(at, ['00', '11'], 'the animations of the lines that are left');
    r.check(xml.includes(path) && xml.includes('<p:bldP spid="3"'), 'one line fewer', 'other animations went too');
});
r.attempt('the slide twice', () => {
    const z = changed((deck) => { deck.slides.push({ ...deck.slides[0] }); }), copy = z.names().find((n) => /^ppt\/slides\/slide\d+\.xml$/.test(n) && n !== SLIDE1 && z.text(n).includes('Look here'));
    rest('the slide twice', z, { parts: [[/^ppt\/presentation\.xml$/, /p:presentation$|p:sldIdLst$/]] });
    if (r.check(copy, 'the slide twice', 'there is no copy')) r.check(z.text(copy) === SLIDE && z.text('ppt/slides/_rels/' + copy.slice(11) + '.rels').includes('media1.mp4'), 'the slide twice', 'the copy is another');
});
r.attempt('a word on a slide with a chart', () => {
    const z = changed((deck) => { deck.slides[1].title = 'Then'; });
    rest('a word on a slide with a chart', z, { parts: [[/^ppt\/slides\/slide2\.xml$/, said('Next')]] });
});
r.attempt('a word of the notes', () => {
    const z = changed((deck) => { deck.slides[1].notes = 'Say that'; });
    rest('a word of the notes', z, { parts: [[/^ppt\/notesSlides\/notesSlide1\.xml$/, said('Say this')]] });
});
r.attempt('a slide taken out', () => {
    const z = changed((deck) => { deck.slides.splice(2, 1); }), xml = z.text(MAIN);
    r.sound('a slide taken out', z);
    r.check(xml.includes('name="Short"') && xml.includes('<p:sld r:id="' + entries[0][1] + '"/>') && !xml.includes(entries[2][1] + '"'), 'a slide taken out', 'the custom show is gone, or names the slide');
    r.check(xml.includes(section('Start', 1, [entries[0][0]])) && xml.includes(section('End', 2, [entries[1][0]])), 'a slide taken out', 'the sections are others: ' + (/<p14:sectionLst[\s\S]*<\/p14:sectionLst>/.exec(xml) || ['none'])[0]);
});
r.done();
