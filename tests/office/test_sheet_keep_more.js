// bro.sheet: a file made by hand, with styles by name, letters of their own formats, a
// picture in a cell, sparklines, a filtered table filled by a query, a chart sheet, a
// control, an embedded object, links with tips, scenarios and protection. One word is
// changed; the rest is as it was.
const { report } = require('./keep_report.js');
const r = report('bro.sheet keeps more');
const HEAD = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n', OPEN = 'http://schemas.openxmlformats.org/', MS = 'http://schemas.microsoft.com/office/';
const REL = OPEN + 'officeDocument/2006/relationships/', S = OPEN + 'spreadsheetml/2006/main', R = OPEN + 'officeDocument/2006/relationships', SHEET = 'application/vnd.openxmlformats-officedocument.spreadsheetml.';
const X14 = MS + 'spreadsheetml/2009/9/main', RICH = 'http://schemas.microsoft.com/office/2022/10/relationships/richValueRel';

// ---- the file ----
const BOLD = '<si><r><t xml:space="preserve">Fresh </t></r><r><rPr><b/><sz val="11"/><color rgb="FFFF0000"/><rFont val="Calibri"/><family val="2"/><scheme val="minor"/></rPr><t>today</t></r></si>';
const STRINGS = ['<si><t>Kind</t></si>', '<si><t>Price</t></si>', '<si><t>Tea</t></si>', '<si><t>Cake</t></si>', BOLD, '<si><t>Fresh today</t></si>', '<si><t>Site</t></si>'];
const font = (more, scheme) => '<font>' + more + '<sz val="11"/><color theme="1"/><name val="Calibri"/><family val="2"/><scheme val="' + (scheme || 'minor') + '"/></font>';
const STYLES = HEAD + '<styleSheet xmlns="' + S + '"><numFmts count="1"><numFmt numFmtId="170" formatCode="0.0&quot; kg&quot;"/></numFmts><fonts count="2">' + font('') + font('<b/>', 'major') + '</fonts>'
    + '<fills count="3"><fill><patternFill patternType="none"/></fill><fill><patternFill patternType="gray125"/></fill><fill><patternFill patternType="solid"><fgColor rgb="FFC6EFCE"/></patternFill></fill></fills>'
    + '<borders count="2"><border><left/><right/><top/><bottom/><diagonal/></border><border diagonalUp="1"><left/><right/><top/><bottom/><diagonal style="thin"><color auto="1"/></diagonal></border></borders>'
    + '<cellStyleXfs count="2"><xf numFmtId="0" fontId="0" fillId="0" borderId="0"/><xf numFmtId="0" fontId="1" fillId="2" borderId="0" applyFill="1"/></cellStyleXfs>'
    + '<cellXfs count="3"><xf numFmtId="0" fontId="0" fillId="0" borderId="0" xfId="0"/><xf numFmtId="0" fontId="1" fillId="2" borderId="0" xfId="1" applyFill="1"/><xf numFmtId="170" fontId="0" fillId="0" borderId="1" xfId="0" applyNumberFormat="1" applyBorder="1"/></cellXfs>'
    + '<cellStyles count="2"><cellStyle name="Good" xfId="1" builtinId="26"/><cellStyle name="Normal" xfId="0" builtinId="0"/></cellStyles><dxfs count="1"><dxf><fill><patternFill><bgColor rgb="FFFFEB9C"/></patternFill></fill></dxf></dxfs>'
    + '<tableStyles count="0" defaultTableStyle="TableStyleMedium2" defaultPivotStyle="PivotStyleLight16"/><extLst><ext uri="{EB79DEF2-80B8-43e5-95BD-54CBDDF9020C}" xmlns:x14="' + X14 + '"><x14:slicerStyles defaultSlicerStyle="SlicerStyleLight1"/></ext></extLst></styleSheet>';
const CONTROLS = '<mc:AlternateContent xmlns:mc="' + OPEN + 'markup-compatibility/2006"><mc:Choice Requires="x14"><controls><mc:AlternateContent><mc:Choice Requires="x14"><control shapeId="1025" r:id="rIdControl" name="Box"><controlPr defaultSize="0" autoFill="0"/></control></mc:Choice></mc:AlternateContent></controls></mc:Choice></mc:AlternateContent>';
const OBJECTS = '<oleObjects><oleObject progId="Package" shapeId="1026" r:id="rIdObject"/></oleObjects>';
const SPARKS = '<ext uri="{05C60535-1F16-4fd2-B633-F4F36F0B64E0}"><x14:sparklineGroups xmlns:xm="' + MS + 'excel/2006/main"><x14:sparklineGroup displayEmptyCellsAs="gap" markers="1"><x14:colorSeries rgb="FF376092"/><x14:sparklines><x14:sparkline><xm:f>Data!B2:B3</xm:f><xm:sqref>F2</xm:sqref></x14:sparkline></x14:sparklines></x14:sparklineGroup></x14:sparklineGroups></ext>';
const SCENARIOS = '<scenarios current="0"><scenario name="High" count="1" user="Ann"><inputCells r="B2" val="9"/></scenario></scenarios>';
const cell = (at, s, v, type) => '<c r="' + at + '"' + (s ? ' s="' + s + '"' : '') + (type ? ' t="' + type + '"' : '') + '><v>' + v + '</v></c>';
const DATA = HEAD + '<worksheet xmlns="' + S + '" xmlns:r="' + R + '" xmlns:x14="' + X14 + '"><sheetPr codeName="First"/><sheetViews><sheetView zoomScale="90" topLeftCell="A1" workbookViewId="0"><pane ySplit="1" topLeftCell="A2" activePane="bottomLeft" state="frozen"/><selection pane="bottomLeft" activeCell="B3" sqref="B3"/></sheetView></sheetViews>'
    + '<sheetFormatPr defaultRowHeight="15"/><cols><col min="1" max="1" width="14" bestFit="1" customWidth="1"/></cols><sheetData><row r="1">' + cell('A1', 0, 0, 's') + cell('B1', 0, 1, 's') + '</row><row r="2">' + cell('A2', 1, 2, 's') + cell('B2', 2, 3) + cell('D2', 0, 4, 's') + cell('E2', 0, 5, 's') + '</row><row r="3">'
    + cell('A3', 0, 3, 's') + cell('B3', 0, 5) + cell('D3', 0, 6, 's') + '<c r="E3" t="e" vm="1"><v>#VALUE!</v></c></row></sheetData>' + SCENARIOS + '<phoneticPr fontId="0"/>'
    + '<hyperlinks><hyperlink ref="D3:D4" r:id="rIdSite" tooltip="Ours" display="Site"/><hyperlink ref="A2" location="Data!B2" tooltip="Its price"/></hyperlinks><pageMargins left="1" right="1" top="1" bottom="1" header="0.5" footer="0.5"/><cellWatches><cellWatch r="B2"/></cellWatches><legacyDrawing r:id="rIdBoxes"/>'
    + '<picture r:id="rIdBack"/>' + OBJECTS + CONTROLS + '<tableParts count="1"><tablePart r:id="rIdTable"/></tableParts><extLst>' + SPARKS + '</extLst></worksheet>';
const TABLE = HEAD + '<table xmlns="' + S + '" id="4" name="Prices" displayName="Prices" ref="A1:B3" tableType="queryTable" totalsRowShown="0" headerRowDxfId="0" comment="From the till"><autoFilter ref="A1:B3"><filterColumn colId="1"><customFilters><customFilter operator="greaterThan" val="2"/></customFilters></filterColumn></autoFilter>'
    + '<sortState ref="A2:B3"><sortCondition descending="1" ref="B2"/></sortState><tableColumns count="2"><tableColumn id="3" name="Kind" uniqueName="3" queryTableFieldId="1"/><tableColumn id="7" name="Price" uniqueName="7" queryTableFieldId="2" dataDxfId="0"/></tableColumns><tableStyleInfo name="TableStyleLight9" showFirstColumn="1" showLastColumn="0" showRowStripes="1" showColumnStripes="0"/></table>';
const BOOK = HEAD + '<workbook xmlns="' + S + '" xmlns:r="' + R + '"><workbookPr codeName="Ours" defaultThemeVersion="166925"/><workbookProtection lockStructure="1"/><bookViews><workbookView xWindow="120" yWindow="60" windowWidth="20000" windowHeight="9000" tabRatio="700" activeTab="1"/></bookViews>'
    + '<sheets><sheet name="Picture" sheetId="8" r:id="rIdChart"/><sheet name="Data" sheetId="2" r:id="rIdData"/></sheets><definedNames><definedName name="_xlnm.Print_Titles" localSheetId="1">Data!$1:$1</definedName><definedName name="Rate" comment="Set in May" hidden="1">Data!$B$2</definedName></definedNames><calcPr calcId="191029" calcMode="manual"/></workbook>';
const PNG = Uint8Array.from(atob('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg=='), (c) => c.charCodeAt(0));
const PARTS = [  // name, content, type, whose it is, id, relationship
    ['xl/workbook.xml', BOOK, SHEET + 'sheet.main+xml', '', 'rId1', REL + 'officeDocument'],
    ['xl/worksheets/sheet1.xml', DATA, SHEET + 'worksheet+xml', 'xl/workbook.xml', 'rIdData', REL + 'worksheet'],
    ['xl/styles.xml', STYLES, SHEET + 'styles+xml', 'xl/workbook.xml', 'rIdStyles', REL + 'styles'],
    ['xl/sharedStrings.xml', HEAD + '<sst xmlns="' + S + '" count="7" uniqueCount="7">' + STRINGS.join('') + '</sst>', SHEET + 'sharedStrings+xml', 'xl/workbook.xml', 'rIdStrings', REL + 'sharedStrings'],
    ['xl/chartsheets/sheet1.xml', HEAD + '<chartsheet xmlns="' + S + '" xmlns:r="' + R + '"><sheetViews><sheetView zoomScale="80" workbookViewId="0"/></sheetViews><drawing r:id="rId1"/></chartsheet>', SHEET + 'chartsheet+xml', 'xl/workbook.xml', 'rIdChart', REL + 'chartsheet'],
    ['xl/drawings/drawing1.xml', HEAD + '<xdr:wsDr xmlns:xdr="' + OPEN + 'drawingml/2006/spreadsheetDrawing" xmlns:a="' + OPEN + 'drawingml/2006/main"><xdr:absoluteAnchor><xdr:pos x="0" y="0"/><xdr:ext cx="9300000" cy="6000000"/><xdr:graphicFrame macro=""><xdr:nvGraphicFramePr><xdr:cNvPr id="2" name="Chart 1"/><xdr:cNvGraphicFramePr/></xdr:nvGraphicFramePr><xdr:xfrm><a:off x="0" y="0"/><a:ext cx="0" cy="0"/></xdr:xfrm><a:graphic><a:graphicData uri="' + OPEN
        + 'drawingml/2006/chart"><c:chart xmlns:c="' + OPEN + 'drawingml/2006/chart" xmlns:r="' + R + '" r:id="rId1"/></a:graphicData></a:graphic></xdr:graphicFrame><xdr:clientData/></xdr:absoluteAnchor></xdr:wsDr>', 'application/vnd.openxmlformats-officedocument.drawing+xml', 'xl/chartsheets/sheet1.xml', 'rId1', REL + 'drawing'],
    ['xl/charts/chart1.xml', HEAD + '<c:chartSpace xmlns:c="' + OPEN + 'drawingml/2006/chart"><c:chart><c:plotArea><c:layout/><c:pieChart><c:varyColors val="1"/><c:ser><c:idx val="0"/><c:order val="0"/><c:explosion val="12"/><c:val><c:numRef><c:f>Data!$B$2:$B$3</c:f></c:numRef></c:val></c:ser></c:pieChart></c:plotArea><c:plotVisOnly val="1"/></c:chart></c:chartSpace>',
        'application/vnd.openxmlformats-officedocument.drawingml.chart+xml', 'xl/drawings/drawing1.xml', 'rId1', REL + 'chart'],
    ['xl/tables/table1.xml', TABLE, SHEET + 'table+xml', 'xl/worksheets/sheet1.xml', 'rIdTable', REL + 'table'],
    ['xl/queryTables/queryTable1.xml', HEAD + '<queryTable xmlns="' + S + '" name="Till" connectionId="1" autoFormatId="16"/>', SHEET + 'queryTable+xml', 'xl/tables/table1.xml', 'rId1', REL + 'queryTable'],
    ['xl/connections.xml', HEAD + '<connections xmlns="' + S + '"><connection id="1" name="Till" type="5" refreshedVersion="6"><dbPr connection="Provider=None" command="Till"/></connection></connections>', SHEET + 'connections+xml', 'xl/workbook.xml', 'rIdQueries', REL + 'connections'],
    ['xl/ctrlProps/ctrlProp1.xml', HEAD + '<formControlPr xmlns="' + X14 + '" objectType="CheckBox" fmlaLink="$B$3" lockText="1"/>', 'application/vnd.ms-excel.controlproperties+xml', 'xl/worksheets/sheet1.xml', 'rIdControl', REL + 'ctrlProp'],
    ['xl/embeddings/oleObject1.bin', Uint8Array.from([1, 2, 3, 250]), 'application/vnd.openxmlformats-officedocument.oleObject', 'xl/worksheets/sheet1.xml', 'rIdObject', REL + 'oleObject'],
    ['xl/drawings/vmlDrawing1.vml', '<xml xmlns:v="urn:schemas-microsoft-com:vml" xmlns:x="urn:schemas-microsoft-com:office:excel"><v:shape id="_x0000_s1025"><x:ClientData ObjectType="Checkbox"/></v:shape></xml>', 'application/vnd.openxmlformats-officedocument.vmlDrawing', 'xl/worksheets/sheet1.xml', 'rIdBoxes', REL + 'vmlDrawing'],
    ['xl/media/image1.png', PNG, 'image/png', 'xl/worksheets/sheet1.xml', 'rIdBack', REL + 'image'],
    ['xl/metadata.xml', HEAD + '<metadata xmlns="' + S + '" xmlns:xlrd="' + MS + 'spreadsheetml/2017/richdata"><metadataTypes count="1"><metadataType name="XLRICHVALUE" minSupportedVersion="120000" copy="1"/></metadataTypes><futureMetadata name="XLRICHVALUE" count="1"><bk><extLst><ext uri="{3e2802c4-a4d2-4d8b-9148-e3be6c30e623}"><xlrd:rvb i="0"/></ext></extLst></bk></futureMetadata><valueMetadata count="1"><bk><rc t="1" v="0"/></bk></valueMetadata></metadata>', SHEET + 'sheetMetadata+xml', 'xl/workbook.xml', 'rIdMetadata', REL + 'sheetMetadata'],
    ['xl/richData/richValueRel.xml', HEAD + '<richValueRels xmlns="' + MS + 'spreadsheetml/2022/richvaluerel" xmlns:r="' + R + '"><rel r:id="rId1"/></richValueRels>', 'application/vnd.ms-excel.richvaluerel+xml', 'xl/workbook.xml', 'rIdPictures', RICH],
];
const MORE = [['xl/worksheets/sheet1.xml', '<Relationship Id="rIdSite" Type="' + REL + 'hyperlink" Target="https://example.com/" TargetMode="External"/>'], ['xl/richData/richValueRel.xml', '<Relationship Id="rId1" Type="' + REL + 'image" Target="/xl/media/image1.png"/>']];
const made = bro.zip.create();
made.add('[Content_Types].xml', HEAD + '<Types xmlns="' + OPEN + 'package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>' + PARTS.map(([name, , type]) => '<Override PartName="/' + name + '" ContentType="' + type + '"/>').join('') + '</Types>');
for (const who of ['', ...PARTS.map((p) => p[0])]) {
    const list = [...PARTS.filter((p) => p[3] === who).map(([name, , , , id, type]) => '<Relationship Id="' + id + '" Type="' + type + '" Target="/' + name + '"/>'), ...MORE.filter((m) => m[0] === who).map((m) => m[1])], at = who.lastIndexOf('/') + 1;
    if (list.length) made.add(who.slice(0, at) + '_rels/' + who.slice(at) + '.rels', HEAD + '<Relationships xmlns="' + OPEN + 'package/2006/relationships">' + list.join('') + '</Relationships>');
}
for (const [name, content] of PARTS) made.add(name, content);
const file = made.finish(), source = bro.zip.open(file);
r.sound('the file as made', source);

// ---- one word ----
// Written anew each time: the numbers of texts, ids, counts, and what Excel works out.
const NEW = [
    [/^xl\/sharedStrings\.xml$/, /^sst( count| uniqueCount|$)/], [/^xl\/worksheets\/sheet1\.xml$/, /\/(v says|c r="[ADE]\d"|tablePart |hyperlink |sheetView |f says)/], [/^xl\/(_rels\/workbook|worksheets\/_rels\/sheet1)\.xml\.rels$/, / Id="/],
    [/^xl\/styles\.xml$/, /^styleSheet\/(numFmts|fonts|fills|borders|cellXfs|dxfs) count/], [/^xl\/workbook\.xml$/, /workbook\/(calcPr|sheets\/sheet) /], [/^xl\/tables\/table1\.xml$/, /^table /],
];
const DATA1 = 'xl/worksheets/sheet1.xml';
const has = (what, z, part, pieces) => { for (const [name, piece] of pieces) r.check(z.has(part) && z.text(part).includes(piece), what, part + ' lost ' + name + ': ' + piece); };
const stays = (what, z) => {
    const xml = z.text(DATA1), main = z.text('xl/workbook.xml'), table = z.text('xl/tables/table1.xml'), styles = z.text('xl/styles.xml'), strings = z.text('xl/sharedStrings.xml');
    has(what, z, DATA1, [['the control', CONTROLS], ['the object', OBJECTS], ['the scenarios', SCENARIOS], ['the sparklines', '<xm:f>Data!B2:B3</xm:f><xm:sqref>F2</xm:sqref>'], ['the watched cell', '<cellWatch r="B2"/>'], ['the picture behind it', '<picture r:id="rIdBack"/>'], ['the selection', 'activeCell="B3" sqref="B3"'], ['the fitted column', 'bestFit="1"'], ['the picture in a cell', '<c r="E3" t="e" vm="1"><v>#VALUE!</v></c>'], ['the style by name', '<c r="A2" s="1"']]);
    r.check(/<hyperlink [^>]*ref="D3:D4"[^>]*tooltip="Ours"/.test(xml) && /tooltip="Its price"/.test(xml), what, DATA1 + ' lost the tips or the range of its links');
    has(what, z, 'xl/workbook.xml', [['its protection', '<workbookProtection lockStructure="1"/>'], ['its name in macros', 'codeName="Ours"'], ['its window', 'windowWidth="20000"'], ['the note of a name', 'comment="Set in May"'], ['that a name is hidden', 'hidden="1"'], ['how it calculates', 'calcMode="manual"'], ['the sheet a name is of', '<definedName name="_xlnm.Print_Titles" localSheetId="1">']]);
    r.equal([...main.matchAll(/<sheet name="(\w+)" sheetId="(\d+)"/g)].map((m) => m[1] + m[2]), ['Picture8', 'Data2'], what + ': the sheets in their order');
    r.check(/activeTab="1"/.test(main), what, 'another sheet is in front');
    r.check(table.includes('tableType="queryTable"') && table.includes('comment="From the till"') && table.includes('headerRowDxfId="0"'), what, 'xl/tables/table1.xml lost attributes of <table>: ' + (/<table [^>]*>/.exec(table) || [''])[0]);
    for (const [name, piece] of [['fonts', font('<b/>', 'major')], ['cellStyles', '<cellStyle name="Good" xfId="1" builtinId="26"/>'], ['borders', '<border diagonalUp="1">']]) r.check(styles.includes(piece), what, 'xl/styles.xml lost in <' + name + '>: ' + piece);
    // The same words with and without a bold one among them stay two texts.
    const all = [...strings.matchAll(/<si>[\s\S]*?<\/si>/g)].map((m) => m[0]), text = (at) => all[Number((new RegExp('<c r="' + at + '"[^>]*><v>(\\d+)').exec(xml) || [])[1])];
    r.equal([text('D2'), text('E2')], [BOLD, STRINGS[5]], what + ': the letters of D2 and E2');
};
const changed = (change) => {
    const book = bro.sheet.open(file);
    change(book.sheet('Data'), book);
    return bro.zip.open(book.toBytes());
};
r.attempt('unchanged', () => {
    const z = changed(() => {});
    r.kept('unchanged', source, z, NEW);
    stays('unchanged', z);
});
r.attempt('one word', () => {
    const z = changed((s) => s.set('A3', 'Pie'));
    r.kept('one word', source, z, [...NEW, [/^xl\/sharedStrings\.xml$/, /says "Cake"/]]);
    stays('one word', z);
    r.check(z.text('xl/sharedStrings.xml').includes('<t>Pie</t>'), 'one word', 'the word is not there');
});
r.attempt('a style over a style', () => {
    const z = changed((s) => s.style('A2', { italic: true })), styles = z.text('xl/styles.xml'), id = Number((/<c r="A2" s="(\d+)"/.exec(z.text(DATA1)) || [])[1]);
    r.kept('a style over a style', source, z, NEW);
    const xf = [...(/<cellXfs[\s\S]*<\/cellXfs>/.exec(styles) || [''])[0].matchAll(/<xf [^>]*>/g)].map((m) => m[0])[id] || '', fonts = [...(/<fonts[\s\S]*<\/fonts>/.exec(styles) || [''])[0].matchAll(/<font>[\s\S]*?<\/font>/g)].map((m) => m[0]);
    r.check(xf.includes('xfId="1"') && xf.includes('fillId="2"'), 'a style over a style', 'it is no "Good" any more: ' + xf);
    const now = fonts[Number((/fontId="(\d+)"/.exec(xf) || [])[1])] || '';
    r.check(now.includes('<i/>') && now.includes('<b/>') && now.includes('<scheme val="major"/>'), 'a style over a style', 'its font lost something: ' + now);
});

// ---- changes that reach the rest ----
r.attempt('a row more', () => {
    const z = changed((s) => s.insertRows(1)), xml = z.text(DATA1), table = z.text('xl/tables/table1.xml');
    r.sound('a row more', z);
    r.equal([(/<inputCells r="(\w+)"/.exec(xml) || [])[1], (/<cellWatch r="(\w+)"/.exec(xml) || [])[1], (/ref="([\w:]+)"[^>]*tooltip="Ours"/.exec(xml) || [])[1], (/<xm:sqref>(\w+)/.exec(xml) || [])[1], (/<autoFilter ref="([\w:]+)"/.exec(table) || [])[1], (/fmlaLink="([^"]+)"/.exec(z.text('xl/ctrlProps/ctrlProp1.xml')) || [])[1], (/<c:f>([^<]+)/.exec(z.text('xl/charts/chart1.xml')) || [])[1]],
        ['B3', 'B3', 'D4:D5', 'F3', 'A2:B4', '$B$4', 'Data!$B$3:$B$4'], 'what named cells names them where they are');
    r.check(table.includes('<filterColumn colId="1">'), 'a row more', 'the table lost what it is filtered by');
    r.check(table.includes('<sortState ref="A3:B4"><sortCondition descending="1" ref="B3"/>'), 'a row more', 'the table lost what it is sorted by: ' + (/<sortState[\s\S]*<\/sortState>/.exec(table) || ['no sortState'])[0]);
});
r.attempt('a cell set again', () => {
    const z = changed((s) => { s.set('D2', 'Old'); s.set('E3', 1); });
    r.check(!z.text('xl/sharedStrings.xml').includes('<r>') && !z.text(DATA1).includes('vm='), 'a cell set again', 'the letters or the picture of what it had are still there');
});
r.done();
