// Tests for whole-page layout prover & CEGIS repair upgrades:
//   1. Nested parent->child container tree propagation (outer grid -> nested flex toolbar)
//   2. Real HarfBuzz word-width text-overflow proof & CEGIS repair across fontScaleRange
//   3. `flex-wrap: wrap` multi-line proving (no false-positive horizontal sum overflow + maxWrapLines)
//   4. Automatic `<style>` `@media (min-width)` breakpoint regime partitioning

document.body.innerHTML = '';

// ---- 1. Nested parent (Grid) -> child (Flex toolbar) tree proof & repair ----
{
    const page = document.createElement('div');
    page.id = 'nested-page';
    page.style.display = 'grid';
    page.style.gridTemplateColumns = '1fr 2fr';
    page.style.columnGap = '12px';

    const sidebar = document.createElement('div');
    sidebar.id = 'sidebar';
    sidebar.textContent = 'Nav';

    // Nested flex toolbar inside the 2fr column: at page width=360px, 2fr gets ~232px,
    // so 3 non-shrinking 110px buttons (330px) MUST overflow the nested child. (min-width: 0
    // lets the column go below the toolbar's content; with min-width: auto the track would
    // grow to hold the buttons and the whole grid would overflow the page instead.)
    const toolbar = document.createElement('div');
    toolbar.id = 'nested-toolbar';
    toolbar.style.display = 'flex';
    toolbar.style.gap = '8px';
    toolbar.style.minWidth = '0';
    for (let i = 0; i < 3; ++i) {
        const b = document.createElement('div');
        b.id = 'tb-btn-' + i;
        b.style.flex = '0 0 110px';
        b.style.minWidth = '110px';
        b.textContent = 'Act' + i;
        toolbar.appendChild(b);
    }
    page.appendChild(sidebar);
    page.appendChild(toolbar);
    document.body.appendChild(page);

    const p0 = bro.verify.proveLayout(page, { widthRange: [360, 1200], recursive: true });
    assert(!p0.proven, 'nested toolbar overflow must be caught');
    assert(p0.checkedContainers >= 2, `expected >= 2 checkedContainers, got ${p0.checkedContainers}`);
    assert(p0.violations.some((v) => v.depth === 1 && v.kind === 'overflow'),
        `expected depth=1 overflow violation, got ${JSON.stringify(p0.violations)}`);

    const r = bro.verify.repairLayout(page, { widthRange: [360, 1200], recursive: true });
    assert(r.proven === true, `CEGIS failed to repair nested tree: ${JSON.stringify(r)}`);
    console.log(`  [PASS] Nested Grid->Flex tree proof & repair: containers=${p0.checkedContainers}, edits=${r.edits.length}`);
}

// ---- 2. Real HarfBuzz word-width text-overflow across fontScaleRange --------
{
    const box = document.createElement('div');
    box.id = 'hb-row';
    box.style.display = 'flex';
    const narrow = document.createElement('div');
    narrow.id = 'long-word-cell';
    narrow.style.flex = '0 0 90px';
    narrow.style.minWidth = '0';  // else the flex item's automatic minimum widens it to the word
    narrow.style.fontSize = '16px';
    narrow.textContent = 'Supercalifragilisticexpialidocious';
    const peer = document.createElement('div');
    peer.style.flex = '1 1 100px';
    peer.textContent = 'OK';
    box.appendChild(narrow);
    box.appendChild(peer);
    document.body.appendChild(box);

    const p0 = bro.verify.proveLayout(box, { widthRange: [320, 900], fontScaleRange: [1.0, 1.5], checkTextOverflow: true });
    assert(!p0.proven && p0.violations.some((v) => v.kind === 'text-overflow'),
        `expected HarfBuzz text-overflow violation, got ${JSON.stringify(p0.violations)}`);

    const r = bro.verify.repairLayout(box, { widthRange: [320, 900], fontScaleRange: [1.0, 1.5], checkTextOverflow: true });
    assert(r.proven === true && r.edits.some((e) => e.property === 'overflow-wrap'),
        `expected overflow-wrap repair, got ${JSON.stringify(r)}`);
    console.log(`  [PASS] HarfBuzz fontScale text-overflow proof & repair: wordW=${p0.violations[0].actual.toFixed(1)}px`);
}

// ---- 3. flex-wrap: wrap (no false-positive horizontal overflow + maxWrapLines) ----
{
    const wrapRow = document.createElement('div');
    wrapRow.id = 'wrap-row';
    wrapRow.style.display = 'flex';
    wrapRow.style.flexWrap = 'wrap';
    wrapRow.style.gap = '8px';
    for (let i = 0; i < 4; ++i) {
        const chip = document.createElement('div');
        chip.style.flex = '0 0 120px';
        chip.textContent = 'Chip ' + i;
        wrapRow.appendChild(chip);
    }
    document.body.appendChild(wrapRow);

    // 4 * 120px = 480px > 320px, but flex-wrap: wrap wraps onto 2 lines -> PROVEN!
    const pWrap = bro.verify.proveLayout(wrapRow, { widthRange: [320, 900], checkTextOverflow: false });
    assert(pWrap.proven === true, `flex-wrap should not false-positive overflow: ${JSON.stringify(pWrap.violations)}`);

    // With maxWrapLines: 1 at 320px, must detect wrap-lines violation (2 lines > 1)!
    const pLines = bro.verify.proveLayout(wrapRow, { widthRange: [320, 900], maxWrapLines: 1, checkTextOverflow: false });
    assert(!pLines.proven && pLines.violations.some((v) => v.kind === 'wrap-lines' && v.actual >= 2),
        `expected wrap-lines violation, got ${JSON.stringify(pLines.violations)}`);
    console.log(`  [PASS] flex-wrap multi-line proof (no false overflow + maxWrapLines=${pLines.violations[0].actual})`);
}

// ---- 4. Automatic <style> @media breakpoint regime partitioning -------------
{
    const st = document.createElement('style');
    st.textContent = `
        #media-grid { display: grid; grid-template-columns: 1fr; gap: 8px; }
        @media (min-width: 640px) {
            #media-grid { grid-template-columns: 1fr 1fr 1fr; }
        }
    `;
    document.head.appendChild(st);

    const mg = document.createElement('div');
    mg.id = 'media-grid';
    for (let i = 0; i < 3; ++i) {
        const c = document.createElement('div');
        c.textContent = 'Card ' + i;
        mg.appendChild(c);
    }
    document.body.appendChild(mg);

    // The test app's body is 1920px wide whatever the viewport, so the grid's width does not
    // follow the media queries' viewport: the prover cannot tie the two, and says so. (It still
    // gives counterexamples under the media queries that hold now: three columns at 320px.)
    const pFixed = bro.verify.proveLayout(mg, { widthRange: [320, 1200], minItemWidth: 140, checkMedia: true });
    assert(!pFixed.proven && pFixed.unsupported.some((u) => u.check === 'media'),
        `a container that does not follow the viewport cannot be split by @media: ${JSON.stringify(pFixed)}`);

    // With the body as wide as the viewport, the grid is too.
    // Without @media partitioning, 3 columns at 320px would violate minItemWidth=140px!
    // With @media (min-width: 640px), [320, 639.99] uses 1 column (320px >= 140px) and
    // [640, 1200] uses 3 columns ((640-16)/3 = 208px >= 140px) -> BOTH regimes PROVEN!
    const oldBodyWidth = document.body.style.width;
    document.body.style.width = 'auto';
    const pMedia = bro.verify.proveLayout(mg, { widthRange: [320, 1200], minItemWidth: 140, checkMedia: true });
    document.body.style.width = oldBodyWidth;
    assert(pMedia.regimes.length === 2, `expected 2 @media regimes, got ${JSON.stringify(pMedia.regimes)}`);
    assert(pMedia.proven === true, `@media responsive grid should be PROVEN across both regimes: ${JSON.stringify(pMedia)}`);
    console.log(`  [PASS] @media breakpoint partitioning: ${pMedia.regimes.length} regimes PROVEN (${pMedia.regimes.map((r) => `[${r.widthMin},${r.widthMax}]`).join(', ')})`);
}

console.log('PASS test_verify_layout_tree_media');
