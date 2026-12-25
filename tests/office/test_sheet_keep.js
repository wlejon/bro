// bro.sheet: a file made by hand, with a pivot table and its slicer, newer
// conditional formats, a link to another workbook, a dynamic array, a LAMBDA and a
// thread of comments. One word is changed; the rest is as it was.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const refused = (f, pattern, what) => {
    let why = null;
    try { f(); } catch (e) { why = e.message; }
    assert(why !== null && pattern.test(why), what + ' is refused: ' + why);
};
const HEAD = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n', OPEN = 'http://schemas.openxmlformats.org/', MS = 'http://schemas.microsoft.com/office/';
const REL = OPEN + 'officeDocument/2006/relationships/', S = OPEN + 'spreadsheetml/2006/main', R = OPEN + 'officeDocument/2006/relationships', SHEET = 'application/vnd.openxmlformats-officedocument.spreadsheetml.';
const X14 = MS + 'spreadsheetml/2009/9/main', XM = MS + 'excel/2006/main', X14DECL = ' xmlns:x14="' + X14 + '"', XMDECL = ' xmlns:xm="' + XM + '"';
const PERSON = '{AAAAAAAA-0000-0000-0000-000000000001}', FIRST = '{BBBBBBBB-0000-0000-0000-000000000001}', REPLY = '{BBBBBBBB-0000-0000-0000-000000000002}', BAR = '{CCCCCCCC-0000-0000-0000-000000000001}';

// ---- the file ----
const text = (at, s) => '<c r="' + at + '" t="inlineStr"><is><t>' + s + '</t></is></c>', number = (at, v, more) => '<c r="' + at + '"' + (more || '') + '><v>' + v + '</v></c>';
const formula = (at, f, v, more, how) => '<c r="' + at + '"' + (more || '') + '><f' + (how || '') + '>' + f + '</f><v>' + v + '</v></c>';
const RULES = '<conditionalFormatting sqref="B2:B4"><cfRule type="dataBar" priority="1"><dataBar><cfvo type="min"/><cfvo type="max"/><color rgb="FF638EC6"/></dataBar><extLst><ext uri="{B025F937-C7B1-47D3-B67F-A62EFF666E3E}"' + X14DECL + '><x14:id>' + BAR + '</x14:id></ext></extLst></cfRule></conditionalFormatting>'
    + '<conditionalFormatting sqref="C2:C4"><cfRule type="iconSet" priority="2"><iconSet iconSet="3Arrows"><cfvo type="percent" val="0"/><cfvo type="percent" val="33"/><cfvo type="percent" val="67"/></iconSet></cfRule></conditionalFormatting>';
const VALIDATION = '<dataValidation type="list" allowBlank="1" showInputMessage="1" showErrorMessage="1" sqref="A2:A4"><formula1>Kinds</formula1></dataValidation>';
const FORMATS14 = '<ext uri="{78C0D931-6437-407d-A8EE-F0AAD7539E65}"' + X14DECL + '><x14:conditionalFormattings>'
    + '<x14:conditionalFormatting' + XMDECL + '><x14:cfRule type="dataBar" id="' + BAR + '"><x14:dataBar minLength="0" maxLength="100" gradient="0"><x14:cfvo type="autoMin"/><x14:cfvo type="autoMax"/><x14:negativeFillColor rgb="FFFF0000"/><x14:axisColor rgb="FF000000"/></x14:dataBar></x14:cfRule><xm:sqref>B2:B4</xm:sqref></x14:conditionalFormatting>'
    + '<x14:conditionalFormatting' + XMDECL + '><x14:cfRule type="iconSet" priority="3" id="{CCCCCCCC-0000-0000-0000-000000000002}"><x14:iconSet iconSet="3Stars"><x14:cfvo type="percent"><xm:f>0</xm:f></x14:cfvo><x14:cfvo type="percent"><xm:f>33</xm:f></x14:cfvo><x14:cfvo type="percent"><xm:f>67</xm:f></x14:cfvo></x14:iconSet></x14:cfRule><xm:sqref>C2:C4</xm:sqref></x14:conditionalFormatting>'
    + '</x14:conditionalFormattings></ext>';
const VALID14 = '<ext uri="{CCE6A557-97BC-4b89-ADB6-D9C93CAAB3DF}"' + X14DECL + '><x14:dataValidations' + XMDECL + ' count="1"><x14:dataValidation type="list" allowBlank="1" showErrorMessage="1"><x14:formula1><xm:f>Report!$D$1:$D$2</xm:f></x14:formula1><xm:sqref>E2:E4</xm:sqref></x14:dataValidation></x14:dataValidations></ext>';
const SLICERS = '<ext uri="{A8765BA9-456A-4dab-B4F3-ACF838C121DE}"' + X14DECL + '><x14:slicerList><x14:slicer r:id="rIdSlicer"/></x14:slicerList></ext>';
const CACHES = '<ext uri="{BBE1A952-AA13-448e-AADC-164F8A28A991}"' + X14DECL + '><x14:slicerCaches><x14:slicerCache r:id="rIdSlicerCache"/></x14:slicerCaches></ext>';
const sheet = (inside) => HEAD + '<worksheet xmlns="' + S + '" xmlns:r="' + R + '">' + inside + '</worksheet>';
const LAMBDA = '_xlfn.LAMBDA(_xlpm.x,_xlpm.x*1.25)';
const DATA = sheet('<sheetData><row r="1">' + text('A1', 'Kind') + text('B1', 'Price') + text('C1', 'Count') + text('E1', 'Where') + text('G1', 'Old note') + '</row>'
    + '<row r="2">' + text('A2', 'Tea') + number('B2', 3) + number('C2', 4) + text('E2', 'North') + formula('G2', '[1]Rates!$B$2*2', 3) + '</row>'
    + '<row r="3">' + text('A3', 'Cake') + number('B3', 5) + number('C3', 2) + formula('G3', 'WithTax(B3)', 6.25) + '</row>'
    + '<row r="4">' + text('A4', 'Milk') + number('B4', 2) + number('C4', 10) + '</row>'
    + '<row r="6">' + formula('G6', '_xlfn._xlws.SORT(B2:B4)', 2, ' cm="1"', ' t="array" ref="G6:G8"') + '</row><row r="7">' + number('G7', 3) + '</row><row r="8">' + number('G8', 5) + '</row></sheetData>'
    + RULES + '<dataValidations count="1">' + VALIDATION + '</dataValidations><legacyDrawing r:id="rIdBoxes"/><extLst>' + FORMATS14 + VALID14 + '</extLst>');
const REPORT = sheet('<sheetData><row r="1">' + text('D1', 'North') + '</row><row r="2">' + text('D2', 'South') + '</row><row r="3">' + text('A3', 'Row Labels') + text('B3', 'Sum of Price') + '</row><row r="4">' + text('A4', 'Cake') + number('B4', 5) + '</row><row r="5">' + text('A5', 'Milk') + number('B5', 2)
    + '</row><row r="6">' + text('A6', 'Tea') + number('B6', 3) + '</row><row r="7">' + text('A7', 'Grand Total') + number('B7', 10) + '</row></sheetData><drawing r:id="rIdDrawing"/><extLst>' + SLICERS + '</extLst>');
const NAMES = '<definedName name="Kinds">Data!$A$2:$A$4</definedName><definedName name="WithTax">' + LAMBDA + '</definedName><definedName name="Slicer_Kind">#N/A</definedName>';
const BOOK = HEAD + '<workbook xmlns="' + S + '" xmlns:r="' + R + '"><sheets><sheet name="Data" sheetId="3" r:id="rIdOne"/><sheet name="Report" sheetId="5" r:id="rIdTwo"/></sheets><externalReferences><externalReference r:id="rIdOther"/></externalReferences><definedNames>' + NAMES
    + '</definedNames><calcPr calcId="191029"/><pivotCaches><pivotCache cacheId="9" r:id="rIdCache"/></pivotCaches><extLst>' + CACHES + '</extLst></workbook>';
const items = (n) => Array.from({ length: n }, (_, i) => '<item x="' + i + '"/>').join('');
const DRAWN = '<xdr:twoCellAnchor editAs="oneCell"><xdr:from><xdr:col>5</xdr:col><xdr:colOff>0</xdr:colOff><xdr:row>1</xdr:row><xdr:rowOff>0</xdr:rowOff></xdr:from><xdr:to><xdr:col>8</xdr:col><xdr:colOff>0</xdr:colOff><xdr:row>9</xdr:row><xdr:rowOff>0</xdr:rowOff></xdr:to>'
    + '<mc:AlternateContent xmlns:mc="' + OPEN + 'markup-compatibility/2006" xmlns:a14="' + MS + 'drawing/2010/main"><mc:Choice Requires="a14"><xdr:graphicFrame macro=""><xdr:nvGraphicFramePr><xdr:cNvPr id="2" name="Kind"/><xdr:cNvGraphicFramePr/></xdr:nvGraphicFramePr><xdr:xfrm><a:off x="0" y="0"/><a:ext cx="0" cy="0"/></xdr:xfrm>'
    + '<a:graphic><a:graphicData uri="' + MS + 'drawing/2010/slicer"><sle:slicer xmlns:sle="' + MS + 'drawing/2010/slicer" name="Kind"/></a:graphicData></a:graphic></xdr:graphicFrame></mc:Choice><mc:Fallback/></mc:AlternateContent><xdr:clientData/></xdr:twoCellAnchor>';
// Those that are to stay byte for byte: name, content, type, whose it is, and how.
const KEPT = [
    ['xl/pivotCache/pivotCacheDefinition1.xml', HEAD + '<pivotCacheDefinition xmlns="' + S + '" xmlns:r="' + R + '" r:id="rId1" refreshedBy="Ann" refreshedVersion="6" createdVersion="6" recordCount="3"><cacheSource type="worksheet"><worksheetSource ref="A1:C4" sheet="Data"/></cacheSource><cacheFields count="3"><cacheField name="Kind" numFmtId="0"><sharedItems count="3"><s v="Tea"/><s v="Cake"/><s v="Milk"/></sharedItems></cacheField><cacheField name="Price" numFmtId="0"><sharedItems containsSemiMixedTypes="0" containsString="0" containsNumber="1" containsInteger="1" minValue="2" maxValue="5"/></cacheField><cacheField name="Count" numFmtId="0"><sharedItems containsSemiMixedTypes="0" containsString="0" containsNumber="1" containsInteger="1" minValue="2" maxValue="10"/></cacheField></cacheFields></pivotCacheDefinition>',
        SHEET + 'pivotCacheDefinition+xml', 'workbook', 'rIdCache', REL + 'pivotCacheDefinition'],
    ['xl/pivotCache/pivotCacheRecords1.xml', HEAD + '<pivotCacheRecords xmlns="' + S + '" count="3"><r><x v="0"/><n v="3"/><n v="4"/></r><r><x v="1"/><n v="5"/><n v="2"/></r><r><x v="2"/><n v="2"/><n v="10"/></r></pivotCacheRecords>', SHEET + 'pivotCacheRecords+xml'],
    ['xl/pivotTables/pivotTable1.xml', HEAD + '<pivotTableDefinition xmlns="' + S + '" name="Prices" cacheId="9" dataCaption="Values" updatedVersion="6" createdVersion="6" indent="0" outline="1" outlineData="1"><location ref="A3:B7" firstHeaderRow="1" firstDataRow="1" firstDataCol="1"/><pivotFields count="3"><pivotField axis="axisRow" showAll="0"><items count="4"><item x="1"/><item x="2"/><item x="0"/><item t="default"/></items></pivotField><pivotField dataField="1" showAll="0"/><pivotField showAll="0"/></pivotFields><rowFields count="1"><field x="0"/></rowFields><rowItems count="4"><i><x/></i><i><x v="1"/></i><i><x v="2"/></i><i t="grand"><x/></i></rowItems><colItems count="1"><i/></colItems><dataFields count="1"><dataField name="Sum of Price" fld="1" baseField="0" baseItem="0"/></dataFields></pivotTableDefinition>',
        SHEET + 'pivotTable+xml', 'sheet2', 'rIdPivot', REL + 'pivotTable'],
    ['xl/slicerCaches/slicerCache1.xml', HEAD + '<slicerCacheDefinition xmlns="' + X14 + '" name="Slicer_Kind" sourceName="Kind"><pivotTables><pivotTable tabId="5" name="Prices"/></pivotTables><data><tabular pivotCacheId="9"><items count="3">' + items(3).replace(/<item /g, '<i ') + '</items></tabular></data></slicerCacheDefinition>',
        'application/vnd.ms-excel.slicerCache+xml', 'workbook', 'rIdSlicerCache', 'http://schemas.microsoft.com/office/2007/relationships/slicerCache'],
    ['xl/slicers/slicer1.xml', HEAD + '<slicers xmlns="' + X14 + '"><slicer name="Kind" cache="Slicer_Kind" caption="Kind" rowHeight="241300"/></slicers>', 'application/vnd.ms-excel.slicer+xml', 'sheet2', 'rIdSlicer', 'http://schemas.microsoft.com/office/2007/relationships/slicer'],
    ['xl/drawings/drawing1.xml', HEAD + '<xdr:wsDr xmlns:xdr="' + OPEN + 'drawingml/2006/spreadsheetDrawing" xmlns:a="' + OPEN + 'drawingml/2006/main">' + DRAWN + '</xdr:wsDr>', 'application/vnd.openxmlformats-officedocument.drawing+xml', 'sheet2', 'rIdDrawing', REL + 'drawing'],
    ['xl/externalLinks/externalLink1.xml', HEAD + '<externalLink xmlns="' + S + '"><externalBook xmlns:r="' + R + '" r:id="rId1"><sheetNames><sheetName val="Rates"/></sheetNames><sheetDataSet><sheetData sheetId="0"><row r="2"><cell r="B2"><v>1.5</v></cell></row></sheetData></sheetDataSet></externalBook></externalLink>', SHEET + 'externalLink+xml', 'workbook', 'rIdOther', REL + 'externalLink'],
    ['xl/metadata.xml', HEAD + '<metadata xmlns="' + S + '" xmlns:xda="' + MS + 'spreadsheetml/2017/dynamicarray"><metadataTypes count="1"><metadataType name="XLDAPR" minSupportedVersion="120000" copy="1" pasteAll="1" pasteValues="1" merge="1" splitFirst="1" rowColShift="1" clearFormats="1" clearComments="1" assign="1" coerce="1" cellMeta="1"/></metadataTypes><futureMetadata name="XLDAPR" count="1"><bk><extLst><ext uri="{bdbb8cdc-fa1e-496e-a857-3c3f30c029c3}"><xda:dynamicArrayProperties fDynamic="1" fCollapsed="0"/></ext></extLst></bk></futureMetadata><cellMetadata count="1"><bk><rc t="1" v="0"/></bk></cellMetadata></metadata>',
        SHEET + 'sheetMetadata+xml', 'workbook', 'rIdMetadata', REL + 'sheetMetadata'],
    ['xl/persons/person.xml', HEAD + '<personList xmlns="' + MS + 'spreadsheetml/2018/threadedcomments"><person displayName="Ann" id="' + PERSON + '" userId="Ann" providerId="None"/></personList>', 'application/vnd.ms-excel.person+xml', 'workbook', 'rIdPersons', 'http://schemas.microsoft.com/office/2017/10/relationships/person'],
    ['xl/threadedComments/threadedComment1.xml', HEAD + '<ThreadedComments xmlns="' + MS + 'spreadsheetml/2018/threadedcomments"><threadedComment ref="A2" dT="2026-01-02T03:04:05.00" personId="' + PERSON + '" id="' + FIRST + '" done="1"><text>Which tea?</text></threadedComment><threadedComment ref="A2" dT="2026-01-02T04:04:05.00" personId="' + PERSON + '" id="' + REPLY + '" parentId="' + FIRST + '"><text>Green</text></threadedComment></ThreadedComments>',
        'application/vnd.ms-excel.threadedcomments+xml', 'sheet1', 'rIdThread', 'http://schemas.microsoft.com/office/2017/10/relationships/threadedComment'],
    ['xl/comments1.xml', HEAD + '<comments xmlns="' + S + '"><authors><author>tc=' + FIRST + '</author></authors><commentList><comment ref="A2" authorId="0" shapeId="0"><text><t>Which tea?</t></text></comment></commentList></comments>', SHEET + 'comments+xml', 'sheet1', 'rIdComments', REL + 'comments'],
    ['xl/drawings/vmlDrawing1.vml', '<xml xmlns:v="urn:schemas-microsoft-com:vml" xmlns:x="urn:schemas-microsoft-com:office:excel"><v:shape id="_x0000_s1025" style="visibility:hidden"><x:ClientData ObjectType="Note"><x:Anchor>1, 15, 1, 2, 3, 15, 5, 3</x:Anchor><x:Row>1</x:Row><x:Column>0</x:Column></x:ClientData></v:shape></xml>', 'application/vnd.openxmlformats-officedocument.vmlDrawing', 'sheet1', 'rIdBoxes', REL + 'vmlDrawing'],
];
const PLAIN = [['xl/workbook.xml', BOOK, SHEET + 'sheet.main+xml'], ['xl/worksheets/sheet1.xml', DATA, SHEET + 'worksheet+xml', 'workbook', 'rIdOne', REL + 'worksheet'], ['xl/worksheets/sheet2.xml', REPORT, SHEET + 'worksheet+xml', 'workbook', 'rIdTwo', REL + 'worksheet']];
const relations = (list) => HEAD + '<Relationships xmlns="' + OPEN + 'package/2006/relationships">' + list.map(([id, type, target, mode]) => '<Relationship Id="' + id + '" Type="' + type + '" Target="' + target + '"' + (mode ? ' TargetMode="' + mode + '"' : '') + '/>').join('') + '</Relationships>';
const made = bro.zip.create(), parts = [...PLAIN, ...KEPT], of = (who) => relations(parts.filter((x) => x[3] === who).map(([name, , , , id, type]) => [id, type, '/' + name]));
made.add('[Content_Types].xml', HEAD + '<Types xmlns="' + OPEN + 'package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>' + parts.map(([name, , type]) => '<Override PartName="/' + name + '" ContentType="' + type + '"/>').join('') + '</Types>');
made.add('_rels/.rels', relations([['rId1', REL + 'officeDocument', 'xl/workbook.xml']]));
made.add('xl/_rels/workbook.xml.rels', of('workbook'));
made.add('xl/worksheets/_rels/sheet1.xml.rels', of('sheet1'));
made.add('xl/worksheets/_rels/sheet2.xml.rels', of('sheet2'));
made.add('xl/pivotCache/_rels/pivotCacheDefinition1.xml.rels', relations([['rId1', REL + 'pivotCacheRecords', 'pivotCacheRecords1.xml']]));
made.add('xl/pivotTables/_rels/pivotTable1.xml.rels', relations([['rId1', REL + 'pivotCacheDefinition', '../pivotCache/pivotCacheDefinition1.xml']]));
made.add('xl/externalLinks/_rels/externalLink1.xml.rels', relations([['rId1', REL + 'externalLinkPath', 'Rates.xlsx', 'External']]));
for (const [name, content] of parts) made.add(name, content);
const file = made.finish(), source = bro.zip.open(file);

// ---- one word ----
const whole = (bytes, what) => {
    const z = bro.zip.open(bytes), types = z.text('[Content_Types].xml');
    for (const n of z.names()) if (/\.(xml|rels)$/.test(n)) assert(!new DOMParser().parseFromString(z.text(n), 'application/xml').querySelector('parsererror'), what + ': ' + n + ' is well formed');
    // Every id a part names has its relationship, and the other way round what it leads to.
    for (const n of z.names().filter((x) => /^xl\/(workbook|worksheets\/sheet\d+|drawings\/drawing\d+)\.xml$/.test(x))) {
        const at = n.lastIndexOf('/') + 1, rels = n.slice(0, at) + '_rels/' + n.slice(at) + '.rels', ids = z.has(rels) ? [...z.text(rels).matchAll(/\bId="([^"]*)"/g)].map((m) => m[1]) : [];
        for (const m of z.text(n).matchAll(/\br:(?:id|embed)="([^"]*)"/g)) assert(ids.includes(m[1]), what + ': ' + n + ' names ' + m[1]);
    }
    for (const [name, , type] of KEPT) {
        if (!z.has(name)) continue;
        const ending = name.slice(name.lastIndexOf('.') + 1);
        assert(types.includes('PartName="/' + name + '" ContentType="' + type + '"') || types.includes('Extension="' + ending + '" ContentType="' + type + '"'), what + ': the type of ' + name);
    }
    return z;
};
const book = bro.sheet.open(file), s = book.sheet('Data');
eq([s.get('G2'), s.get('G3'), s.rows('G6:G8')], [3, 6.25, [[2], [3], [5]]], 'as the file says');
s.set('G1', 'New note');
eq([s.get('G2'), s.get('G3'), s.rows('G6:G8')], [3, 6.25, [[2], [3], [5]]], 'a change keeps what the other workbook gave');
const bytes = book.toBytes(), z = whole(bytes, 'one word'), xml = z.text('xl/worksheets/sheet1.xml'), report = z.text('xl/worksheets/sheet2.xml'), main = z.text('xl/workbook.xml');
for (const [name] of KEPT) {
    assert(z.has(name), name + ' is there');
    eq([...z.read(name)], [...source.read(name)], name);
}
for (const [what, part, piece] of [
    ['conditional formats', xml, RULES], ['a list over a name', xml, VALIDATION], ['bars and icons of 2010', xml, FORMATS14], ['a list on another sheet', xml, VALID14], ['the boxes of comments', xml, '<legacyDrawing r:id="rIdBoxes"/>'],
    ['a formula to another workbook', xml, '<f>[1]Rates!$B$2*2</f><v>3</v>'], ['a call of a LAMBDA', xml, 'WithTax(B3)</f><v>6.25</v>'], ['a dynamic array', xml, ' cm="1"><f t="array" ref="G6:G8">_xlfn._xlws.SORT(B2:B4)</f>'],
    ['the slicers of a sheet', report, SLICERS], ['the slicer caches', main, CACHES], ['the LAMBDA', main, LAMBDA], ['the name of a list', main, '>Data!$A$2:$A$4<'], ['the name of a slicer', main, 'name="Slicer_Kind"'],
    ['the link', main, '<externalReferences><externalReference r:id="rIdOther"/></externalReferences>'], ['the cache of the pivot', main, 'cacheId="9"'],
]) assert(part.includes(piece), what + ' stay: ' + piece);
// A slicer knows its sheet by this number.
assert(/<sheet name="Report" sheetId="5"/.test(main) && /<sheet name="Data" sheetId="3"/.test(main), 'the sheets keep their numbers');
eq(bro.sheet.open(bytes).sheet('Data').get('G1'), 'New note', 'and the word is changed');

// ---- changes that reach them ----
const moved = bro.sheet.open(file);
moved.sheet('Data').insertRows(1, 2);
const after = whole(moved.toBytes(), 'two rows more'), there = after.text('xl/worksheets/sheet1.xml');
assert(there.includes('<xm:sqref>B4:B6</xm:sqref>') && there.includes('<xm:sqref>C4:C6</xm:sqref>') && there.includes('<xm:sqref>E4:E6</xm:sqref>'), 'the newer rules follow');
assert(after.text('xl/pivotCache/pivotCacheDefinition1.xml').includes('ref="A3:C6"') && after.text('xl/threadedComments/threadedComment1.xml').includes('ref="A4"'), 'and the pivot and the thread');
const renamed = bro.sheet.open(file);
renamed.sheet('Report').name = 'Summary';
assert(whole(renamed.toBytes(), 'another name').text('xl/worksheets/sheet1.xml').includes('<xm:f>Summary!$D$1:$D$2</xm:f>'), 'a list on a sheet with another name');
refused(() => bro.sheet.open(file).remove('Report'), /slicer/i, 'taking away the pivot a slicer is for');
console.log('bro.sheet keeps ok');
