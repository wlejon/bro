// Formally Verified Continuous Layout Prover (`bro.verify.proveLayout`) & CEGIS
// Self-Healing Layout Repair (`bro.verify.repairLayout`) Verification:
//   1. Flexbox overflow across continuous [320, 1200]px: fits at 800px, overflows at narrow
//      widths -> LraSimplex finds exact counterexample -> repairLayout fixes -> proven + live DOM verified!
//   2. Flexbox minItemWidth (hit-target >= 48px) violation -> counterexample -> CEGIS repair -> proven!
//   3. CSS Grid imbalanced fr tracks (0.15fr 3fr) starving column 0 below 80px at 360px ->
//      counterexample -> CEGIS repair rebalances fr tracks -> proven + live getBoundingClientRect() verified!
//   4. Sibling overlap via negative margin -> LraSimplex proves overlap -> repairLayout clears -> proven!
//   5. APCA / WCAG contrast failure -> Oklab hue-preserving repair -> re-proven!

function makeEl(tag, styles, text) {
    const el = document.createElement(tag);
    for (const [k, v] of Object.entries(styles || {})) el.style[k] = v;
    if (text) el.textContent = text;
    return el;
}

// ---- 1. Flexbox Overflow across Continuous Viewport Range -------------------
{
    const row = makeEl('div', {
        display: 'flex', width: '800px', padding: '12px', gap: '12px', boxSizing: 'border-box',
    });
    const a = makeEl('div', { flexBasis: '260px', flexShrink: '0', height: '40px' });
    const b = makeEl('div', { flexBasis: '260px', flexShrink: '0', height: '40px' });
    row.appendChild(a); row.appendChild(b);
    document.body.appendChild(row);

    // At 800px it fits fine, so naive single-viewport audit wouldn't see the 320px overflow!
    const at800 = bro.verify.proveLayout(row, { widthRange: [700, 1200] });
    assert(at800.proven === true && at800.status === 'PROVEN' && at800.solver === 'css-piecewise-linear',
           `should prove overflow-free on [700, 1200]: ${JSON.stringify(at800)}`);

    const bad = bro.verify.proveLayout(row, { widthRange: [320, 1200] });
    assert(bad.proven === false, 'must detect overflow on [320, 1200]');
    const ov = bad.violations.find(v => v.kind === 'overflow');
    assert(ov && ov.counterexampleWidth >= 320 && ov.counterexampleWidth <= 560,
           `expected overflow counterexample in [320, 560], got ${ov ? ov.counterexampleWidth : 'none'}`);

    const rep = bro.verify.repairLayout(row, { widthRange: [320, 1200], minItemWidth: 64 });
    assert(rep.proven === true && rep.remainingViolations === 0, `repairLayout failed: ${JSON.stringify(rep.report.violations)}`);

    // Cross-check on REAL live htmlayout at narrowest width (320px)!
    row.style.width = '320px';
    const rRow = row.getBoundingClientRect();
    const rB = b.getBoundingClientRect();
    assert(rB.right <= rRow.right - 11.5, `live DOM still overflowed at 320px: ${rB.right} > ${rRow.right - 12}`);
    assert(a.getBoundingClientRect().width >= 63.5 && rB.width >= 63.5, 'live DOM items below 64px');
    document.body.removeChild(row);
    console.log(`  [PASS] SMT Flexbox overflow: ceWidth=${ov.counterexampleWidth.toFixed(1)}px -> CEGIS repaired (${rep.edits.length} edits, live 320px verified)`);
}

// ---- 2. Flexbox Hit-Target minItemWidth Violation ---------------------------
{
    const bar = makeEl('div', { display: 'flex', width: '600px', padding: '8px', gap: '8px', boxSizing: 'border-box' });
    const btns = [];
    for (let i = 0; i < 4; ++i) {
        const btn = makeEl('div', { flexBasis: i === 0 ? '40px' : '200px', flexShrink: '1', height: '44px' });
        btns.push(btn); bar.appendChild(btn);
    }
    document.body.appendChild(bar);

    const bad = bro.verify.proveLayout(bar, { widthRange: [320, 1000], minItemWidth: 52 });
    assert(bad.proven === false && bad.violations.some(v => v.kind === 'min-width'),
           'must detect minItemWidth violation on narrow button');

    const rep = bro.verify.repairLayout(bar, { widthRange: [320, 1000], minItemWidth: 52 });
    assert(rep.proven === true, `minItemWidth repair failed: ${JSON.stringify(rep.report.violations)}`);

    bar.style.width = '320px';
    for (let i = 0; i < 4; ++i) {
        const w = btns[i].getBoundingClientRect().width;
        assert(w >= 51.5, `live button[${i}] shrunk below 52px at 320px: ${w.toFixed(1)}px`);
    }
    document.body.removeChild(bar);
    console.log(`  [PASS] SMT Flexbox minItemWidth (>=52px): repaired in ${rep.iterations} CEGIS iter(s), live 320px verified`);
}

// ---- 3. CSS Grid Imbalanced fr Tracks ---------------------------------------
{
    const grid = makeEl('div', {
        display: 'grid', width: '900px', gridTemplateColumns: '0.15fr 3fr', columnGap: '16px',
        padding: '10px', boxSizing: 'border-box',
    });
    const nav = makeEl('div', { height: '60px' });
    const main = makeEl('div', { height: '60px' });
    grid.appendChild(nav); grid.appendChild(main);
    document.body.appendChild(grid);

    const bad = bro.verify.proveLayout(grid, { widthRange: [360, 1200], minItemWidth: 80 });
    assert(bad.proven === false && bad.violations.some(v => v.kind === 'min-width'),
           'must detect starved grid column below 80px');

    const rep = bro.verify.repairLayout(grid, { widthRange: [360, 1200], minItemWidth: 80 });
    assert(rep.proven === true, `grid repair failed: ${JSON.stringify(rep.report.violations)}`);

    grid.style.width = '360px';
    const rNav = nav.getBoundingClientRect();
    const rMain = main.getBoundingClientRect();
    assert(rNav.width >= 79.5 && rMain.width >= 79.5,
           `live grid column starved at 360px: nav=${rNav.width.toFixed(1)}, main=${rMain.width.toFixed(1)}`);
    document.body.removeChild(grid);
    console.log(`  [PASS] SMT CSS Grid fr rebalance: cols='${grid.style.gridTemplateColumns}', live 360px nav=${rNav.width.toFixed(1)}px >= 80px`);
}

// ---- 4. Sibling Overlap via Negative Margin ---------------------------------
{
    const row = makeEl('div', { display: 'flex', width: '500px', gap: '0px', boxSizing: 'border-box' });
    const c1 = makeEl('div', { flexBasis: '160px', height: '40px' });
    const c2 = makeEl('div', { flexBasis: '160px', marginLeft: '-24px', height: '40px' });
    row.appendChild(c1); row.appendChild(c2);
    document.body.appendChild(row);

    const bad = bro.verify.proveLayout(row, { widthRange: [400, 900] });
    assert(bad.proven === false && bad.violations.some(v => v.kind === 'overlap'), 'must detect sibling overlap');

    const rep = bro.verify.repairLayout(row, { widthRange: [400, 900] });
    assert(rep.proven === true, 'overlap repair failed');
    assert(c2.getBoundingClientRect().left >= c1.getBoundingClientRect().right - 0.5, 'live siblings still overlap');
    document.body.removeChild(row);
    console.log(`  [PASS] SMT sibling overlap: detected & repaired cleanly`);
}

// ---- 4b. Overflow from the items' automatic minimum (min-width: auto) -------
{
    const row = makeEl('div', { display: 'flex', width: '800px', gap: '8px', boxSizing: 'border-box' });
    const w1 = makeEl('div', { flex: '1 1 0', height: '30px' }, 'Internationalization');
    const w2 = makeEl('div', { flex: '1 1 0', height: '30px' }, 'Telecommunications');
    row.appendChild(w1); row.appendChild(w2);
    document.body.appendChild(row);

    // flex: 1 1 0 shares the row, but neither item goes below its longest word.
    const bad = bro.verify.proveLayout(row, { widthRange: [200, 900] });
    assert(bad.status === 'COUNTEREXAMPLE' && bad.violations.some(v => v.kind === 'overflow'),
           `content minimums must overflow at 200px: ${JSON.stringify(bad)}`);

    const rep = bro.verify.repairLayout(row, { widthRange: [200, 900] });
    assert(rep.proven === true, `content-minimum repair failed: ${JSON.stringify(rep)}`);
    row.style.width = '200px';
    const rRow = row.getBoundingClientRect();
    assert(w2.getBoundingClientRect().right <= rRow.right + 0.5,
           `live DOM still overflowed at 200px: ${w2.getBoundingClientRect().right} > ${rRow.right}`);
    document.body.removeChild(row);
    console.log(`  [PASS] content-minimum overflow: repaired with ${rep.edits.map(e => e.property).join(', ')}, live 200px verified`);
}

// ---- 5. APCA + WCAG Contrast Verification & Oklab Repair --------------------
{
    const card = makeEl('div', {
        display: 'flex', width: '400px', padding: '12px', backgroundColor: '#e6eef8', boxSizing: 'border-box',
    });
    const label = makeEl('div', { color: '#8fa4bf', flexBasis: '180px', height: '32px' }, 'Low contrast blue label');
    card.appendChild(label);
    document.body.appendChild(card);

    const bad = bro.verify.proveLayout(card, { widthRange: [320, 800], minApca: 60, minWcag: 4.5 });
    assert(bad.proven === false && bad.violations.some(v => v.kind === 'contrast'), 'must detect low APCA/WCAG contrast');

    const rep = bro.verify.repairLayout(card, { widthRange: [320, 800], minApca: 60, minWcag: 4.5 });
    assert(rep.proven === true, `contrast repair failed: ${JSON.stringify(rep.report.violations)}`);
    document.body.removeChild(card);
    console.log(`  [PASS] APCA/WCAG Oklab contrast repair: #8fa4bf -> ${label.style.color} (re-proven)`);
}

// ---- 6. Lengths in em and rem ------------------------------------------------
{
    const row = makeEl('div', { display: 'flex', width: '600px', fontSize: '10px' });
    const boxes = [0, 1].map(() => makeEl('div', { flex: 'none', boxSizing: 'content-box', width: '10em', padding: '0 1rem', height: '20px' }));
    boxes.forEach((b) => row.appendChild(b));
    document.body.appendChild(row);
    const prove = (widthRange, more = {}) => bro.verify.proveLayout(row, { widthRange, ...more });

    // Each is 10 x 10 px and 2 x 16 px of padding: 264 px for both.
    assert(prove([265, 800]).status === 'PROVEN', JSON.stringify(prove([265, 800])));
    assert(prove([255, 800]).status === 'COUNTEREXAMPLE', 'too narrow for both');
    // At twice the size of text they are twice as wide.
    const big = { fontScaleRange: [1, 2] };
    assert(prove([529, 800], big).status === 'PROVEN', JSON.stringify(prove([529, 800], big)));
    assert(prove([500, 800], big).status === 'COUNTEREXAMPLE', 'too narrow for both at twice the size');
    row.style.fontSize = '20px';
    assert(prove([455, 800]).status === 'COUNTEREXAMPLE' && prove([465, 800]).status === 'PROVEN', "em is the item's font size");
    row.style.fontSize = '10px';

    // The row's own gap counts whole, not as its number in px.
    row.style.columnGap = '3rem';
    assert(prove([300, 800]).status === 'COUNTEREXAMPLE' && prove([313, 800]).status === 'PROVEN', 'a gap of 48 px');
    // 2 x 264 px and 96 px at twice the size.
    assert(prove([625, 800], big).status === 'PROVEN' && prove([615, 800], big).status === 'COUNTEREXAMPLE', 'a gap of 96 px');
    document.body.removeChild(row);
    console.log('  [PASS] em and rem lengths');
}

// ---- 7. A nested container at the widths its text leaves it --------------------
{
    const fonts = { fontScaleRange: [1, 1.5] };
    const row = makeEl('div', { display: 'flex', gap: '8px', width: '900px', font: '16px sans-serif' });
    const buttons = ['Save', 'Open file', 'Export', 'Close'].map((words) =>
        makeEl('div', { display: 'inline-flex', padding: '4px 8px', boxSizing: 'content-box' }, words));
    buttons.forEach((b) => row.appendChild(b));
    document.body.appendChild(row);

    // At 1.5 times the size a button is as much wider, never the width it has at 1.
    const wide = bro.verify.proveLayout(row, { widthRange: [600, 900], ...fonts });
    assert(wide.status === 'PROVEN' && wide.checkedContainers === 5, JSON.stringify(wide));
    // One that can be narrower than its text still is.
    buttons[1].style.minWidth = '0';
    const squeezed = bro.verify.proveLayout(row, { widthRange: [100, 900], ...fonts });
    const inside = squeezed.violations.filter((v) => v.depth === 1);
    assert(squeezed.status === 'COUNTEREXAMPLE' && inside.length > 0, JSON.stringify(squeezed));
    document.body.removeChild(row);
    console.log('  [PASS] nested containers and the font scale');
}

console.log('test_verify_prove_repair_layout OK');
