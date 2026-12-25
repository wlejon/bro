// Charts on slides, for js/office_slides.js: each a chart part with the workbook its
// numbers are in, so that PowerPoint can edit them. bro.sheet makes and reads both
// (js/office_sheet_charts.js).

(function () {
    const office = globalThis.__bro_office;
    const { NS, el } = office;
    const { Slides, box } = office.slides;

    Slides.prototype.chart = function (id, o) {
        void globalThis.bro.sheet;  // which is made at its first use
        const { xml, book } = office.chartWith(o.chart, o, 'slides'), pkg = this.pkg, b = this.place(o, this.w - 1.4, this.h - 2.3);
        const part = pkg.add(pkg.free('ppt/charts/chart', '.xml'), xml, office.CHART), inside = pkg.add(pkg.free('ppt/embeddings/Microsoft_Excel_Sheet', '.xlsx'), book.toBytes(), office.BOOK);
        pkg.relate(part, 'package', inside, { id: 'rId1' });
        return el('p:graphicFrame', {}, [
            el('p:nvGraphicFramePr', {}, el('p:cNvPr', { id, name: o.name || 'Chart ' + id, descr: o.alt }) + '<p:cNvGraphicFramePr><a:graphicFrameLocks noGrp="1"/></p:cNvGraphicFramePr><p:nvPr/>'), box('p:xfrm', { ...b, rotate: undefined }),
            el('a:graphic', {}, el('a:graphicData', { uri: NS.c }, el('c:chart', { 'xmlns:c': NS.c, 'r:id': this.relate('chart', part) }))),
        ]);
    };

    // A chart part as the options that make it, or null.
    office.slides.readChart = (root) => globalThis.bro.sheet ? office.chartValues(root) : null;
})();
