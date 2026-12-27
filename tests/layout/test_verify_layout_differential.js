// bro.verify.proveLayout against the real layout engine: for each container, the verdict over
// a width range must agree with htmlayout at sampled widths.
//   - PROVEN: no sampled width overflows or puts an item below minItemWidth.
//   - A sampled failure: the verdict is not PROVEN.
//   - Every counterexample width really fails, in the way the violation says.

document.body.innerHTML = '';

function makeEl(tag, styles, text) {
    const el = document.createElement(tag);
    for (const [k, v] of Object.entries(styles || {})) el.style[k] = v;
    if (text) el.textContent = text;
    return el;
}

const kTol = 0.75;

function emitFormalCex(obj) {
    console.error('FORMAL_COUNTEREXAMPLE_JSON: ' + JSON.stringify(obj));
}

// What the live layout gets wrong at container width W.
function liveFailures(c, W, opts) {
    c.style.width = W + 'px';
    const cr = c.getBoundingClientRect();
    const cs = getComputedStyle(c);
    const left = cr.left + parseFloat(cs.paddingLeft) + parseFloat(cs.borderLeftWidth);
    const right = cr.right - parseFloat(cs.paddingRight) - parseFloat(cs.borderRightWidth);
    const out = [];
    for (const ch of c.children) {
        const r = ch.getBoundingClientRect();
        const m = getComputedStyle(ch);
        if (r.right > right + kTol || r.right + parseFloat(m.marginRight) > right + kTol ||
            r.left < left - kTol || r.left - parseFloat(m.marginLeft) < left - kTol) {
            out.push({ kind: 'overflow', el: ch, width: r.width });
        }
        if (opts.minItemWidth && r.width < opts.minItemWidth - kTol) out.push({ kind: 'min-width', el: ch, width: r.width });
    }
    return out;
}

const cases = [
    {
        name: 'two min-width items',
        build: () => makeEl('div', { display: 'flex' }, null),
        items: [{ flex: '1 1 0', minWidth: '250px' }, { flex: '1 1 0', minWidth: '250px' }],
        range: [320, 900],
    },
    {
        name: 'two 60% items',
        build: () => makeEl('div', { display: 'flex', flexShrink: '0' }),
        items: [{ width: '60%', flexShrink: '0' }, { width: '60%', flexShrink: '0' }],
        range: [320, 900],
    },
    {
        name: 'fixed grid tracks',
        build: () => makeEl('div', { display: 'grid', gridTemplateColumns: 'repeat(3, 200px)' }),
        items: [{}, {}, {}],
        range: [300, 900],
    },
    {
        name: 'grid that fits',
        build: () => makeEl('div', { display: 'grid', gridTemplateColumns: '1fr 2fr', columnGap: '12px' }),
        items: [{ text: 'Nav' }, { text: 'Main' }],
        range: [300, 1200],
        opts: { minItemWidth: 60 },
    },
    {
        name: 'grid with a long word',
        build: () => makeEl('div', { display: 'grid', gridTemplateColumns: '1fr 1fr 1fr', columnGap: '8px' }),
        items: [{ text: 'Supercalifragilistic' }, { text: 'b' }, { text: 'c' }],
        range: [200, 900],
        opts: { minItemWidth: 80 },
    },
    {
        name: 'shrinking row with a long word',
        build: () => makeEl('div', { display: 'flex', gap: '10px', padding: '6px', boxSizing: 'border-box' }),
        items: [{ flex: '1 1 0', text: 'Antidisestablishmentarianism' }, { flex: '1 1 200px', text: 'ok' },
                { flex: '0 0 60px' }],
        range: [200, 900],
        opts: { minItemWidth: 50 },
    },
    {
        name: 'row that fits',
        build: () => makeEl('div', { display: 'flex', gap: '8px' }),
        items: [{ flex: '1 1 200px', text: 'Alpha' }, { flex: '1 1 200px', text: 'Beta' }, { flex: '0 0 40px' }],
        range: [300, 1200],
        opts: { minItemWidth: 40 },
    },
    {
        name: 'max-width and grow',
        build: () => makeEl('div', { display: 'flex', gap: '4px' }),
        items: [{ flex: '1 1 100px', maxWidth: '150px' }, { flex: '2 1 50px', minWidth: '90px' },
                { flex: '0 1 300px', minWidth: '0' }],
        range: [180, 1000],
        opts: { minItemWidth: 70 },
    },
    {
        name: 'content-box padding',
        build: () => makeEl('div', { display: 'flex', border: '3px solid black', padding: '0 9px' }),
        items: [{ flex: '0 0 120px', padding: '0 10px', border: '2px solid red' }, { flex: '1 1 auto', text: 'grow' }],
        range: [150, 700],
    },
    {
        name: 'percent basis with px minimum',
        build: () => makeEl('div', { display: 'flex' }),
        items: [{ flex: '1 1 30%', minWidth: '140px' }, { flex: '1 1 30%', minWidth: '140px' }, { flex: '1 1 40%' }],
        range: [200, 900],
        opts: { minItemWidth: 100 },
    },
    {
        name: 'column',
        build: () => makeEl('div', { display: 'flex', flexDirection: 'column' }),
        items: [{ width: '260px' }, { text: 'stretches' }, { alignSelf: 'flex-start', text: 'fits its content' }],
        range: [200, 900],
    },
    {
        name: 'wrapping chips',
        build: () => makeEl('div', { display: 'flex', flexWrap: 'wrap', gap: '8px' }),
        items: [{ flex: '0 0 150px' }, { flex: '0 0 150px' }, { flex: '1 1 220px', minWidth: '220px' }],
        range: [180, 900],
        opts: { minItemWidth: 120 },
    },
    {
        name: 'column that fits',
        build: () => makeEl('div', { display: 'flex', flexDirection: 'column', padding: '0 10px' }),
        items: [{ width: '260px' }, { text: 'stretches' }, { alignSelf: 'center', text: 'fits its content' }],
        range: [280, 900],
    },
    {
        name: 'wrapping chips that fit',
        build: () => makeEl('div', { display: 'flex', flexWrap: 'wrap', gap: '8px' }),
        items: [{ flex: '0 0 150px' }, { flex: '0 0 150px' }, { flex: '1 1 220px', minWidth: '220px' }],
        range: [230, 900],
        opts: { minItemWidth: 120 },
    },
    {
        name: 'percent basis that fits',
        build: () => makeEl('div', { display: 'flex' }),
        items: [{ flex: '1 1 30%', minWidth: '140px' }, { flex: '1 1 30%', minWidth: '140px' }, { flex: '1 1 40%' }],
        range: [300, 900],
        opts: { minItemWidth: 10 },
    },
    {
        name: 'grid share that fits',
        build: () => makeEl('div', { display: 'grid', gridTemplateColumns: '120px 1fr 3fr', columnGap: '10px' }),
        items: [{ text: 'a' }, { text: 'Two words' }, { text: 'main' }],
        range: [420, 1400],
        opts: { minItemWidth: 70 },
    },
    {
        // Whether min-content includes the item's own padding decides this one: the word is
        // about 190px, so the item's floor is ~230px with the padding and ~190px without.
        name: 'padded item with a long word',
        build: () => makeEl('div', { display: 'flex' }),
        items: [{ flex: '1 1 0', padding: '0 20px', text: 'Incomprehensibilities' }, { flex: '0 0 100px' }],
        range: [300, 900],
    },
    {
        name: 'padded item with a long word that fits',
        build: () => makeEl('div', { display: 'flex' }),
        items: [{ flex: '1 1 0', padding: '0 20px', text: 'Incomprehensibilities' }, { flex: '0 0 100px' }],
        range: [420, 900],
    },
    {
        name: 'gap shorthand',
        build: () => makeEl('div', { display: 'flex', gap: '40px' }),
        items: [{ flex: '0 0 200px' }, { flex: '0 0 200px' }],
        range: [400, 900],
    },
    {
        name: 'gap shorthand that fits',
        build: () => makeEl('div', { display: 'flex', gap: '40px' }),
        items: [{ flex: '0 0 200px' }, { flex: '0 0 200px' }],
        range: [441, 900],
    },
    {
        name: 'wrapping item wider than the line',
        build: () => makeEl('div', { display: 'flex', flexWrap: 'wrap' }),
        items: [{ flex: '0 0 260px' }, { flex: '1 1 50px' }],
        range: [200, 600],
    },
    {
        name: 'calc() width that overflows',
        build: () => makeEl('div', { display: 'flex' }),
        items: [{ width: 'calc(50% + 10px)', flexShrink: '0' }, { width: 'calc(50% + 10px)', flexShrink: '0' }],
        range: [300, 900],
    },
    {
        name: 'calc() width that fits',
        build: () => makeEl('div', { display: 'flex', gap: '10px' }),
        items: [{ width: 'calc(50% - 10px)', flexShrink: '0' }, { width: 'calc(50% - 10px)', flexShrink: '0' }],
        range: [300, 900],
    },
    {
        name: 'percent margin that overflows',
        build: () => makeEl('div', { display: 'flex' }),
        items: [{ flex: '0 0 200px', marginLeft: '10%' }, { flex: '0 0 150px' }],
        range: [300, 900],
    },
    {
        name: 'percent margin that fits',
        build: () => makeEl('div', { display: 'flex' }),
        items: [{ flex: '1 1 0', marginLeft: '10%' }, { flex: '0 0 100px' }],
        range: [300, 900],
    },
    {
        name: 'percent padding that overflows',
        build: () => makeEl('div', { display: 'flex' }),
        items: [{ flex: '0 0 200px', paddingRight: '20%' }, { flex: '0 0 120px' }],
        range: [300, 900],
    },
    {
        name: 'percent padding that fits',
        build: () => makeEl('div', { display: 'flex' }),
        items: [{ flex: '0 0 100px', paddingRight: '20%' }, { flex: '1 1 0' }],
        range: [300, 900],
    },
];

let proven = 0, refuted = 0, unsupported = 0;
for (const tc of cases) {
    const c = tc.build();
    c.style.boxSizing = c.style.boxSizing || 'border-box';
    for (const it of tc.items) {
        const { text, ...style } = it;
        const ch = makeEl('div', Object.assign({ height: '20px' }, style), text);
        c.appendChild(ch);
    }
    document.body.appendChild(c);
    const opts = Object.assign({ widthRange: tc.range, checkTextOverflow: false, checkOverlap: false }, tc.opts || {});
    const rep = bro.verify.proveLayout(c, opts);
    const items = Array.from(c.children);

    const samples = [];
    for (let k = 0; k <= 40; ++k) samples.push(tc.range[0] + (tc.range[1] - tc.range[0]) * k / 40);
    const sampled = samples.map((W) => ({ W, f: liveFailures(c, W, opts) })).filter((s) => s.f.length > 0);

    if (rep.status === 'PROVEN') {
        ++proven;
        if (sampled.length > 0) {
            emitFormalCex({
                kind: 'layout-false-proven',
                caseName: tc.name,
                range: tc.range,
                counterexampleWidth: sampled[0].W,
                liveFailures: sampled.slice(0, 3).map((s) => ({ width: s.W, kinds: s.f.map((x) => x.kind) })),
                summary: `${tc.name}: PROVEN, but live layout fails at W=${sampled[0].W}`,
            });
        }
        assert(sampled.length === 0,
            `${tc.name}: PROVEN, but live layout fails at ${JSON.stringify(sampled.slice(0, 3).map((s) => [s.W, s.f.map((x) => [x.kind, x.width])]))}`);
    } else if (rep.status === 'COUNTEREXAMPLE') {
        ++refuted;
        for (const v of rep.violations) {
            const live = liveFailures(c, v.counterexampleWidth, opts);
            const want = v.kind === 'min-width' ? 'min-width' : 'overflow';
            if (v.kind === 'min-width') {
                const el = items[v.itemIndex];
                if (!live.some((x) => x.kind === want && x.el === el)) {
                    emitFormalCex({
                        kind: 'layout-spurious-counterexample',
                        caseName: tc.name,
                        violationKind: v.kind,
                        counterexampleWidth: v.counterexampleWidth,
                        itemIndex: v.itemIndex,
                        summary: `${tc.name}: counterexample ${v.message} does not happen live`,
                    });
                }
                assert(live.some((x) => x.kind === want && x.el === el),
                    `${tc.name}: counterexample ${v.message} does not happen live: ${JSON.stringify(live.map((x) => [x.kind, items.indexOf(x.el), x.width]))}`);
            } else {
                if (!live.some((x) => x.kind === want)) {
                    emitFormalCex({
                        kind: 'layout-spurious-counterexample',
                        caseName: tc.name,
                        violationKind: v.kind,
                        counterexampleWidth: v.counterexampleWidth,
                        summary: `${tc.name}: counterexample ${v.message} does not happen live`,
                    });
                }
                assert(live.some((x) => x.kind === want),
                    `${tc.name}: counterexample ${v.message} does not happen live`);
            }
        }
    } else {
        ++unsupported;
        assert(rep.unsupported.length > 0, `${tc.name}: ${rep.status} without a reason`);
    }
    if (sampled.length > 0) {
        assert(rep.status !== 'PROVEN', `${tc.name}: live layout fails but the prover says PROVEN`);
    }
    console.log(`  [${rep.status}] ${tc.name}: ${rep.violations.length} violation(s), live failures at ${sampled.length}/41 widths`);
    document.body.removeChild(c);
}

// The font-scale axis: fontScale F lays the text out at F times its font size, which the live
// layout gets by scaling the container's font-size (the items inherit it).
{
    const icon = '<span style="display:inline-block;width:16px;height:16px;margin-right:4px"></span>';
    const fontCases = [
        { name: 'text row under font scaling', items: [{ flex: '1 1 0', text: 'Configuration' }, { flex: '1 1 0', text: 'Preferences' }],
          range: [200, 700], fonts: [0.8, 1.6], opts: { minItemWidth: 90 } },
        { name: 'text row under font scaling that fits', items: [{ flex: '1 1 0', text: 'Go' }, { flex: '1 1 0', text: 'Back' }],
          range: [200, 700], fonts: [0.8, 1.6], opts: { minItemWidth: 60 } },
        { name: 'text grid under font scaling', grid: true, items: [{ text: 'Notifications' }, { text: 'Profile' }, { text: 'Accessibility' }],
          range: [200, 800], fonts: [1, 1.5], opts: {} },
        // The container's own gaps and padding, in units of its font and of its width.
        { name: 'an em gap that fits', style: { gap: '1em' }, items: [{ flex: '0 0 100px' }, { flex: '0 0 100px' }],
          range: [225, 700], fonts: [1, 1.5], want: 'PROVEN' },
        { name: 'an em gap that grows too wide', style: { gap: '1em' }, items: [{ flex: '0 0 100px' }, { flex: '0 0 100px' }],
          range: [218, 700], fonts: [1, 1.5], want: 'COUNTEREXAMPLE' },
        { name: 'em padding that fits', style: { padding: '0 1em' }, items: [{ flex: '0 0 200px' }],
          range: [249, 700], fonts: [1, 1.5], want: 'PROVEN' },
        { name: 'em padding that grows too wide', style: { padding: '0 calc(1em + 2px)' }, items: [{ flex: '0 0 200px' }],
          range: [246, 700], fonts: [1, 1.5], want: 'COUNTEREXAMPLE' },
        { name: 'a percentage gap that fits', style: { gap: '2%' }, items: [{ flex: '0 0 147px' }, { flex: '0 0 147px' }],
          range: [301, 900], fonts: [1, 1], want: 'PROVEN' },
        { name: 'a percentage gap that does not', style: { gap: '2%' }, items: [{ flex: '0 0 149px' }, { flex: '0 0 149px' }],
          range: [301, 900], fonts: [1, 1], want: 'COUNTEREXAMPLE' },
        { name: 'a percentage gap of a padded grid', style: { display: 'grid', gridTemplateColumns: '1fr 1fr 1fr', gap: '5%', padding: '0 20px' },
          items: [{}, {}, {}], range: [200, 900], fonts: [1, 1.5], opts: { minItemWidth: 47 }, want: 'PROVEN' },
        { name: 'a percentage gap that leaves columns too narrow', style: { display: 'grid', gridTemplateColumns: '1fr 1fr 1fr', gap: '5%', padding: '0 20px' },
          items: [{}, {}, {}], range: [200, 900], fonts: [1, 1.5], opts: { minItemWidth: 50 }, want: 'COUNTEREXAMPLE' },
        { name: 'auto-fill beside a percentage gap', style: { display: 'grid', gridTemplateColumns: 'repeat(auto-fill, minmax(100px, 1fr))', gap: '4%' },
          items: [{}, {}, {}, {}], range: [120, 900], fonts: [1, 1], opts: { minItemWidth: 100 }, want: 'PROVEN' },
        // Items whose content is not text alone.
        { name: 'icon buttons that fit', items: [0, 1].map(() => ({ flex: 'none', padding: '0 8px', html: icon + 'Save' })),
          range: [190, 700], fonts: [1, 1.5], want: 'PROVEN' },
        { name: 'icon buttons that do not', items: [0, 1].map(() => ({ flex: 'none', padding: '0 8px', html: icon + 'Save' })),
          range: [160, 700], fonts: [1, 1.5], want: 'COUNTEREXAMPLE' },
        { name: 'letter-spacing in px', items: [0, 1].map(() => ({ flex: 'none', letterSpacing: '3px', text: 'Export' })),
          range: [190, 700], fonts: [1, 1.5], want: 'PROVEN' },
        { name: 'letter-spacing in em', items: [0, 1].map(() => ({ flex: 'none', letterSpacing: '0.2em', text: 'Export' })),
          range: [190, 700], fonts: [1, 1.5], want: 'COUNTEREXAMPLE' },
        { name: 'letter-spacing in em from the container', style: { letterSpacing: '0.2em' },
          items: [0, 1].map(() => ({ flex: 'none', text: 'Export' })), range: [190, 700], fonts: [1, 1.5], want: 'COUNTEREXAMPLE' },
        { name: 'flex buttons with letter-spacing', items: [0, 1].map(() => ({ flex: 'none', display: 'inline-flex', letterSpacing: '3px', text: 'Export' })),
          range: [190, 700], fonts: [1, 1.5], want: 'PROVEN' },
        { name: 'flex buttons with letter-spacing in em', items: [0, 1].map(() => ({ flex: 'none', display: 'inline-flex', letterSpacing: '0.2em', text: 'Export' })),
          range: [190, 700], fonts: [1, 1.5], want: 'COUNTEREXAMPLE' },
        { name: 'boxes in em inside the items', items: [0, 1].map(() => ({ flex: 'none', html: '<div style="padding:0 1em;margin-left:0.5em">Go</div>' })),
          range: [150, 700], fonts: [1, 2], want: 'COUNTEREXAMPLE' },
        { name: 'nested flex rows', items: [0, 1].map(() => ({ flex: 'none', html: '<div style="display:flex;gap:0.5em">' + icon + '<span>Open</span></div>' })),
          range: [215, 700], fonts: [1, 1.5], want: 'PROVEN' },
        { name: 'words that wrap around an icon', items: [{ flex: '1 1 0', html: icon + ' Accessibility and more' }, { flex: '1 1 0', text: 'b' }],
          range: [100, 700], fonts: [1, 1.5], want: 'COUNTEREXAMPLE' },
    ];
    for (const tc of fontCases) {
        const c = makeEl('div', tc.grid ? { display: 'grid', gridTemplateColumns: '1fr 1fr 1fr', columnGap: '6px' }
                                        : { display: 'flex', gap: '6px' });
        c.style.boxSizing = 'border-box';
        c.style.fontSize = '16px';
        Object.assign(c.style, tc.style || {});
        for (const it of tc.items) {
            const { text, html, ...style } = it;
            const item = makeEl('div', Object.assign({ height: '20px' }, style), text);
            if (html) item.innerHTML = html;
            c.appendChild(item);
        }
        document.body.appendChild(c);
        const opts = Object.assign({ widthRange: tc.range, fontScaleRange: tc.fonts, checkTextOverflow: false, checkOverlap: false }, tc.opts);
        const rep = bro.verify.proveLayout(c, opts);
        const at = (W, F) => { c.style.fontSize = (16 * F) + 'px'; return liveFailures(c, W, opts); };
        const sampled = [];
        for (let a = 0; a <= 16; ++a) {
            for (let b = 0; b <= 4; ++b) {
                const W = tc.range[0] + (tc.range[1] - tc.range[0]) * a / 16;
                const F = tc.fonts[0] + (tc.fonts[1] - tc.fonts[0]) * b / 4;
                if (at(W, F).length > 0) sampled.push([W, F]);
            }
        }
        if (rep.status === 'PROVEN') {
            ++proven;
            if (sampled.length > 0) {
                emitFormalCex({
                    kind: 'layout-false-proven',
                    caseName: tc.name,
                    counterexampleWidth: sampled[0][0],
                    counterexampleFontScale: sampled[0][1],
                    summary: `${tc.name}: PROVEN, but live layout fails at W=${sampled[0][0]} F=${sampled[0][1]}`,
                });
            }
            assert(sampled.length === 0, `${tc.name}: PROVEN, but live layout fails at ${JSON.stringify(sampled.slice(0, 3))}`);
        } else if (rep.status === 'COUNTEREXAMPLE') {
            ++refuted;
            for (const v of rep.violations) {
                const live = at(v.counterexampleWidth, v.counterexampleFontScale);
                if (live.length === 0) {
                    emitFormalCex({
                        kind: 'layout-spurious-counterexample',
                        caseName: tc.name,
                        counterexampleWidth: v.counterexampleWidth,
                        counterexampleFontScale: v.counterexampleFontScale,
                        summary: `${tc.name}: counterexample ${v.message} does not happen live`,
                    });
                }
                assert(live.length > 0, `${tc.name}: counterexample ${v.message} does not happen live`);
            }
        } else {
            ++unsupported;
        }
        if (sampled.length > 0) assert(rep.status !== 'PROVEN', `${tc.name}: live layout fails but the prover says PROVEN`);
        if (tc.want) assert(rep.status === tc.want, `${tc.name}: ${rep.status}, not ${tc.want}: ${JSON.stringify([rep.unsupported, rep.violations])}`);
        console.log(`  [${rep.status}] ${tc.name}: ${rep.violations.length} violation(s), live failures at ${sampled.length}/85 points`);
        document.body.removeChild(c);
    }
}

// What the prover does not model is reported, not proved.
function expectUnsupported(name, build, opts) {
    const c = build();
    document.body.appendChild(c);
    const rep = bro.verify.proveLayout(c, Object.assign({ widthRange: [300, 900] }, opts || {}));
    assert(rep.status === 'UNSUPPORTED' && !rep.proven && rep.unsupported.length > 0,
        `${name} must be UNSUPPORTED: ${JSON.stringify(rep)}`);
    document.body.removeChild(c);
    console.log(`  [UNSUPPORTED] ${name}: ${rep.unsupported[0].reason}`);
}
function withChildren(styles, kids) {
    const c = makeEl('div', styles);
    for (const k of kids) c.appendChild(makeEl('div', Object.assign({ height: '20px' }, k)));
    return c;
}
expectUnsupported('vw calc() width', () => withChildren({ display: 'flex' }, [{ width: 'calc(100vw - 20px)' }, { flex: '1' }]));
expectUnsupported('min() width', () => withChildren({ display: 'flex' }, [{ width: 'min(50%, 200px)' }, { flex: '1' }]));
expectUnsupported('explicit grid column', () =>
    withChildren({ display: 'grid', gridTemplateColumns: '1fr 1fr 1fr' }, [{}, { gridColumn: '3' }, {}]));
expectUnsupported('grid span', () =>
    withChildren({ display: 'grid', gridTemplateColumns: '1fr 1fr 1fr' }, [{ gridColumn: 'span 2' }, {}, {}]));
expectUnsupported('percent container padding', () => withChildren({ display: 'flex', padding: '0 5%' }, [{ flex: '0 0 100px' }]));
expectUnsupported('multi-track auto-fill tracks', () =>
    withChildren({ display: 'grid', gridTemplateColumns: 'repeat(auto-fill, 100px 50px)' }, [{}, {}]));
function item(style, html) {
    const c = makeEl('div', { display: 'flex' });
    const kid = makeEl('div', Object.assign({ flex: '1 1 0' }, style));
    kid.innerHTML = html;
    c.appendChild(kid);
    c.appendChild(makeEl('div', { flex: '0 0 100px' }));
    return c;
}
const scaled = { fontScaleRange: [0.8, 1.5] };
expectUnsupported('a content width held to a maximum under font scaling', () => item({}, '<div style="max-width:60px">Label here</div>'), scaled);
expectUnsupported('a text field under font scaling', () => item({}, '<input>'), scaled);
expectUnsupported('another widest word as the font grows', () => item({ letterSpacing: '6px' }, 'WWWW iiiiiiiii'), scaled);
expectUnsupported('padding in ch under font scaling', () => item({ padding: '0 2ch' }, 'Label'), scaled);
expectUnsupported('percentage row-gap under overlapping column items', () =>
    withChildren({ display: 'flex', flexDirection: 'column', rowGap: '5%' }, [{}, { marginTop: '-4px' }]));

// @media and @container rules are found in every sheet of the cascade, not only <style> text:
// here a constructed sheet, which has none.
{
    const cq = new CSSStyleSheet();
    cq.replaceSync('@container (min-width: 400px) { .cq-x { color: red; } }');
    document.adoptedStyleSheets = [cq];
    expectUnsupported('container queries in a constructed sheet', () => withChildren({ display: 'flex' }, [{ flex: '0 0 100px' }]));

    const mq = new CSSStyleSheet();
    mq.replaceSync('#mq-row { display: flex; gap: 8px; } @media (min-width: 700px) { #mq-row { gap: 300px; } }');
    document.adoptedStyleSheets = [mq];
    const oldBodyWidth = document.body.style.width;
    document.body.style.width = 'auto';
    const c = withChildren({}, [{ flex: '0 0 200px' }, { flex: '0 0 200px' }]);
    c.id = 'mq-row';
    document.body.appendChild(c);
    // 200 + 300 + 200 = 700: the wide gap from 700px on just fits, and below it 408px is enough.
    const rep = bro.verify.proveLayout(c, { widthRange: [420, 1200] });
    assert(rep.regimes.length === 2 && rep.regimes[1].widthMin === 700 && rep.status === 'PROVEN',
        `@media in a constructed sheet must split the range at 700px: ${JSON.stringify(rep)}`);
    // (Without the split, the 300px gap in force at the 1920px viewport would overflow at 420px.)
    document.body.removeChild(c);
    document.body.style.width = oldBodyWidth;
    document.adoptedStyleSheets = [];
    console.log(`  [PROVEN] @media in a constructed sheet: regimes ${rep.regimes.map((r) => `[${r.widthMin},${r.widthMax}]`).join(', ')}`);
}

// Whether htmlayout's min-content includes the item's own padding decides these: the item's
// floor is measured live, and the range starts just below or just above where it overflows.
{
    const c = withChildren({ display: 'flex', boxSizing: 'border-box' }, [{ flex: '0 0 100px' }]);
    const item = makeEl('div', { flex: '1 1 0', padding: '0 20px', height: '20px' }, 'Incomprehensibilities');
    c.insertBefore(item, c.firstChild);
    document.body.appendChild(c);
    c.style.width = '10px';
    const floor = item.getBoundingClientRect().width;  // border box at its automatic minimum
    const edge = floor + 100;
    assert(floor > 60, `the item's floor is its word plus 40px padding: ${floor}`);
    const below = bro.verify.proveLayout(c, { widthRange: [edge - 15, 900], checkTextOverflow: false });
    assert(below.status === 'COUNTEREXAMPLE' && below.violations[0].counterexampleWidth < edge,
        `overflow below ${edge.toFixed(1)}px: ${JSON.stringify(below.violations)}`);
    assert(liveFailures(c, below.violations[0].counterexampleWidth, {}).length > 0, 'the counterexample overflows live');
    const above = bro.verify.proveLayout(c, { widthRange: [edge + 1, 900], checkTextOverflow: false });
    assert(above.status === 'PROVEN', `no overflow from ${(edge + 1).toFixed(1)}px: ${JSON.stringify(above)}`);
    document.body.removeChild(c);
    console.log(`  [PASS] padded item's floor ${floor.toFixed(1)}px: overflow below ${edge.toFixed(1)}px, proven above`);
}

// Adversarial audit regressions [C3], [C4], [M2]:
{
    // [C3] flex-wrap + calc() + negative margin: shares a line & overlaps at W=320 even though wrapped at W=1440.
    const c = withChildren({ display: 'flex', flexWrap: 'wrap', width: '800px', boxSizing: 'border-box' }, [
        { width: 'calc(60% - 50px)', marginRight: '-20px', flexShrink: '0' },
        { width: 'calc(60% - 50px)', flexShrink: '0' },
    ]);
    document.body.appendChild(c);
    const rep = bro.verify.proveLayout(c, { widthRange: [320, 1440], checkMedia: false });
    assert(rep.status === 'COUNTEREXAMPLE' && rep.violations.some((v) => v.kind === 'overlap'),
        `flex-wrap + calc() + negative margin must catch overlap at narrow W, got ${JSON.stringify(rep)}`);
    document.body.removeChild(c);

    // [C4] grid item calc()/percentage margin resolves against fixed track width (400px), not container width (500px).
    const g = withChildren({ display: 'grid', gridTemplateColumns: '400px 100px', width: '500px', boxSizing: 'border-box' }, [
        { width: '350px', marginLeft: 'calc(200px - 30%)' },
        { width: '50px' },
    ]);
    document.body.appendChild(g);
    const repG = bro.verify.proveLayout(g, { widthRange: [500, 800], checkMedia: false });
    assert(repG.status === 'COUNTEREXAMPLE' && repG.violations.some((v) => v.kind === 'overflow'),
        `grid item calc() margin against 400px track must catch 30px overflow, got ${JSON.stringify(repG)}`);
    document.body.removeChild(g);

    // [C4] grid item % margin inside an fr track must report UNSUPPORTED (never falsely PROVEN).
    expectUnsupported('grid item % margin in fr track', () =>
        withChildren({ display: 'grid', gridTemplateColumns: '1fr 1fr', width: '500px', boxSizing: 'border-box' }, [
            { width: '100px', marginLeft: '10%' },
            { width: '100px' },
        ]));

    // [M2] Nested calc() / parenthesized sub-expressions (> 15 chars, guarding against UAF in CalcParser).
    const nc = withChildren({ display: 'flex', width: '400px', boxSizing: 'border-box' }, [
        { width: 'calc((2 * 20%) - 10px)', flexShrink: '0' },
        { width: 'calc(calc(2 * 20%) - 10px)', flexShrink: '0' },
    ]);
    document.body.appendChild(nc);
    const repN = bro.verify.proveLayout(nc, { widthRange: [320, 800], checkMedia: false });
    assert(repN.status === 'PROVEN', `nested calc() must parse cleanly and prove, got ${JSON.stringify(repN)}`);
    document.body.removeChild(nc);

    // [M25] flex-direction: row-reverse & column-reverse negative-margin overlap direction!
    const rr = withChildren({ display: 'flex', flexDirection: 'row-reverse', width: '500px', boxSizing: 'border-box' }, [
        { flex: '0 0 120px', marginLeft: '-24px' },
        { flex: '0 0 120px' },
    ]);
    document.body.appendChild(rr);
    const repRR = bro.verify.proveLayout(rr, { widthRange: [320, 700], checkMedia: false });
    assert(repRR.status === 'COUNTEREXAMPLE' && repRR.violations.some((v) => v.kind === 'overlap'),
        `row-reverse negative marginLeft on item[0] must catch overlap with item[1], got ${JSON.stringify(repRR)}`);
    {
        const r0 = rr.children[0].getBoundingClientRect();
        const r1 = rr.children[1].getBoundingClientRect();
        assert(r1.right > r0.left + 1.0, `row-reverse live rects must overlap: r1.right=${r1.right} vs r0.left=${r0.left}`);
    }
    document.body.removeChild(rr);

    const cr = withChildren({ display: 'flex', flexDirection: 'column-reverse', width: '400px', boxSizing: 'border-box' }, [
        { width: '200px', marginTop: '-16px' },
        { width: '200px' },
    ]);
    document.body.appendChild(cr);
    const repCR = bro.verify.proveLayout(cr, { widthRange: [300, 600], checkMedia: false });
    assert(repCR.status === 'COUNTEREXAMPLE' && repCR.violations.some((v) => v.kind === 'overlap'),
        `column-reverse negative marginTop on item[0] must catch overlap with item[1], got ${JSON.stringify(repCR)}`);
    {
        const r0 = cr.children[0].getBoundingClientRect();
        const r1 = cr.children[1].getBoundingClientRect();
        assert(r1.bottom > r0.top + 1.0, `column-reverse live rects must overlap: r1.bottom=${r1.bottom} vs r0.top=${r0.top}`);
    }
    document.body.removeChild(cr);

    // [M25] Adversarial audit CRITICAL-1..4 regressions:
    // (C1a) flex-end + negative marginRight overflows right edge live -> COUNTEREXAMPLE!
    const feOv = withChildren({ display: 'flex', justifyContent: 'flex-end', width: '400px', boxSizing: 'border-box' }, [
        { flex: '0 0 200px', marginRight: '-40px' },
    ]);
    document.body.appendChild(feOv);
    const repFeOv = bro.verify.proveLayout(feOv, { widthRange: [300, 600], checkMedia: false });
    assert(repFeOv.status === 'COUNTEREXAMPLE' && repFeOv.violations.some((v) => v.kind === 'overflow'),
        `flex-end + negative marginRight must catch right-edge overflow, got ${JSON.stringify(repFeOv)}`);
    assert(liveFailures(feOv, repFeOv.violations[0].counterexampleWidth, {}).length > 0, 'flex-end right overflow live');
    document.body.removeChild(feOv);

    // (C1b) flex-end + negative marginLeft fits cleanly live -> PROVEN (no false COUNTEREXAMPLE)!
    const feOk = withChildren({ display: 'flex', justifyContent: 'flex-end', width: '400px', boxSizing: 'border-box' }, [
        { flex: '0 0 100px', marginLeft: '-20px' },
    ]);
    document.body.appendChild(feOk);
    const repFeOk = bro.verify.proveLayout(feOk, { widthRange: [300, 600], checkMedia: false });
    assert(repFeOk.status === 'PROVEN',
        `flex-end + negative marginLeft that fits cleanly must be PROVEN, got ${JSON.stringify(repFeOk)}`);
    assert(liveFailures(feOk, 300, {}).length === 0 && liveFailures(feOk, 600, {}).length === 0, 'flex-end fits live');
    document.body.removeChild(feOk);

    // (C1c) column align-items: flex-end + negative marginRight -> COUNTEREXAMPLE!
    const colFe = withChildren({ display: 'flex', flexDirection: 'column', alignItems: 'flex-end', width: '400px', boxSizing: 'border-box' }, [
        { width: '200px', marginRight: '-40px' },
    ]);
    document.body.appendChild(colFe);
    const repColFe = bro.verify.proveLayout(colFe, { widthRange: [300, 600], checkMedia: false });
    assert(repColFe.status === 'COUNTEREXAMPLE' && repColFe.violations.some((v) => v.kind === 'overflow'),
        `column align-items:flex-end + negative marginRight must catch overflow, got ${JSON.stringify(repColFe)}`);
    assert(liveFailures(colFe, repColFe.violations[0].counterexampleWidth, {}).length > 0, 'column flex-end overflow live');
    document.body.removeChild(colFe);

    // (C2) Multi-item saturation between endpoints with negative calc() margin -> NEVER false PROVEN!
    const satRow = withChildren({ display: 'flex', width: '500px', boxSizing: 'border-box' }, [
        { flex: '1 0 100px', maxWidth: '300px' },
        { flex: '0 0 250px', marginRight: 'calc(100px - 25%)' },
    ]);
    document.body.appendChild(satRow);
    const repSat = bro.verify.proveLayout(satRow, { widthRange: [400, 650], checkMedia: false });
    assert(repSat.status !== 'PROVEN',
        `multi-item saturation overflow between endpoints must NEVER be PROVEN, got ${JSON.stringify(repSat)}`);
    if (repSat.status === 'COUNTEREXAMPLE') {
        assert(liveFailures(satRow, repSat.violations[0].counterexampleWidth, {}).length > 0, 'satRow cex live');
    }
    document.body.removeChild(satRow);

    // (C3a & C3b) flex-wrap multi-item line & flex-grow with negative marginRight -> COUNTEREXAMPLE!
    const wrapMulti = withChildren({ display: 'flex', flexWrap: 'wrap', width: '320px', boxSizing: 'border-box' }, [
        { flex: '0 0 200px' },
        { flex: '0 0 150px', marginRight: '-80px' },
    ]);
    document.body.appendChild(wrapMulti);
    const repWM = bro.verify.proveLayout(wrapMulti, { widthRange: [300, 350], checkMedia: false });
    assert(repWM.status === 'COUNTEREXAMPLE' && repWM.violations.some((v) => v.kind === 'overflow'),
        `flex-wrap multi-item line negative marginRight must catch overflow, got ${JSON.stringify(repWM)}`);
    assert(liveFailures(wrapMulti, repWM.violations[0].counterexampleWidth, {}).length > 0, 'wrapMulti overflow live');
    document.body.removeChild(wrapMulti);

    const wrapGrow = withChildren({ display: 'flex', flexWrap: 'wrap', width: '400px', boxSizing: 'border-box' }, [
        { flex: '1 0 100px', marginRight: '-80px' },
    ]);
    document.body.appendChild(wrapGrow);
    const repWG = bro.verify.proveLayout(wrapGrow, { widthRange: [300, 500], checkMedia: false });
    assert(repWG.status === 'COUNTEREXAMPLE' && repWG.violations.some((v) => v.kind === 'overflow'),
        `flex-wrap flex-grow + negative marginRight must catch overflow, got ${JSON.stringify(repWG)}`);
    assert(liveFailures(wrapGrow, repWG.violations[0].counterexampleWidth, {}).length > 0, 'wrapGrow overflow live');
    document.body.removeChild(wrapGrow);

    // (C4a & C4b) grid fr track negative marginLeft & stretched negative marginRight -> COUNTEREXAMPLE!
    const gFrL = withChildren({ display: 'grid', gridTemplateColumns: '1fr', width: '400px', boxSizing: 'border-box' }, [
        { width: '200px', marginLeft: '-40px' },
    ]);
    document.body.appendChild(gFrL);
    const repGFrL = bro.verify.proveLayout(gFrL, { widthRange: [300, 600], checkMedia: false });
    assert(repGFrL.status === 'COUNTEREXAMPLE' && repGFrL.violations.some((v) => v.kind === 'overflow'),
        `grid 1fr + negative marginLeft must catch overflow, got ${JSON.stringify(repGFrL)}`);
    assert(liveFailures(gFrL, repGFrL.violations[0].counterexampleWidth, {}).length > 0, 'gFrL overflow live');
    document.body.removeChild(gFrL);

    const gFrR = withChildren({ display: 'grid', gridTemplateColumns: '1fr', width: '400px', boxSizing: 'border-box' }, [
        { marginRight: '-60px' },
    ]);
    document.body.appendChild(gFrR);
    const repGFrR = bro.verify.proveLayout(gFrR, { widthRange: [300, 600], checkMedia: false });
    assert(repGFrR.status === 'COUNTEREXAMPLE' && repGFrR.violations.some((v) => v.kind === 'overflow'),
        `grid 1fr stretched + negative marginRight must catch overflow, got ${JSON.stringify(repGFrR)}`);
    assert(liveFailures(gFrR, repGFrR.violations[0].counterexampleWidth, {}).length > 0, 'gFrR overflow live');
    document.body.removeChild(gFrR);

    // [M25] Negative-margin border-box edge overflow (even when total outer width <= avail!)
    const negL = withChildren({ display: 'flex', width: '400px', boxSizing: 'border-box' }, [
        { flex: '0 0 200px', marginLeft: '-30px' },
        { flex: '0 0 150px' },
    ]);
    document.body.appendChild(negL);
    const repNegL = bro.verify.proveLayout(negL, { widthRange: [350, 600], checkMedia: false });
    assert(repNegL.status === 'COUNTEREXAMPLE' && repNegL.violations.some((v) => v.kind === 'overflow'),
        `negative marginLeft pushing item[0] past left edge must catch overflow, got ${JSON.stringify(repNegL)}`);
    assert(liveFailures(negL, repNegL.violations[0].counterexampleWidth, {}).length > 0,
        'negative marginLeft counterexample overflows live');
    document.body.removeChild(negL);

    const negR = withChildren({ display: 'flex', width: '400px', boxSizing: 'border-box' }, [
        { flex: '0 0 360px', marginRight: '-120px' },
    ]);
    document.body.appendChild(negR);
    const repNegR = bro.verify.proveLayout(negR, { widthRange: [300, 340], checkMedia: false });
    assert(repNegR.status === 'COUNTEREXAMPLE' && repNegR.violations.some((v) => v.kind === 'overflow'),
        `negative marginRight hiding border-box right overflow must catch overflow, got ${JSON.stringify(repNegR)}`);
    assert(liveFailures(negR, repNegR.violations[0].counterexampleWidth, {}).length > 0,
        'negative marginRight counterexample overflows live');
    document.body.removeChild(negR);

    const negCol = withChildren({ display: 'flex', flexDirection: 'column', width: '400px', boxSizing: 'border-box' }, [
        { width: '200px', marginLeft: '-25px' },
    ]);
    document.body.appendChild(negCol);
    const repNegCol = bro.verify.proveLayout(negCol, { widthRange: [300, 500], checkMedia: false });
    assert(repNegCol.status === 'COUNTEREXAMPLE' && repNegCol.violations.some((v) => v.kind === 'overflow'),
        `column negative marginLeft must catch left-edge overflow, got ${JSON.stringify(repNegCol)}`);
    assert(liveFailures(negCol, repNegCol.violations[0].counterexampleWidth, {}).length > 0,
        'column negative marginLeft counterexample overflows live');
    document.body.removeChild(negCol);

    // [Real-app dogfooding regressions]
    // 1. repeat(auto-fill / auto-fit, minmax(Mpx, 1fr)) and minmax(0, 1fr)
    {
        const afOk = withChildren({ display: 'grid', gridTemplateColumns: 'repeat(auto-fill, minmax(180px, 1fr))', gap: '12px', width: '600px', boxSizing: 'border-box' }, [
            {}, {}, {}, {},
        ]);
        document.body.appendChild(afOk);
        const repAfOk = bro.verify.proveLayout(afOk, { widthRange: [200, 900], checkMedia: false });
        assert(repAfOk.status === 'PROVEN', `auto-fill minmax(180px, 1fr) must PROVEN for [200,900], got ${JSON.stringify(repAfOk)}`);
        for (const W of [200, 350, 372, 373, 564, 565, 900]) {
            assert(liveFailures(afOk, W, {}).length === 0, `auto-fill live failure at W=${W}`);
        }
        const repAfBad = bro.verify.proveLayout(afOk, { widthRange: [120, 900], checkMedia: false });
        assert(repAfBad.status === 'COUNTEREXAMPLE', `auto-fill minmax(180px, 1fr) must refute at W=120, got ${JSON.stringify(repAfBad)}`);
        assert(liveFailures(afOk, repAfBad.violations[0].counterexampleWidth, {}).length > 0, 'auto-fill counterexample overflows live');
        document.body.removeChild(afOk);

        const mm0 = withChildren({ display: 'grid', gridTemplateColumns: 'repeat(2, minmax(0, 1fr))', gap: '8px', width: '600px', boxSizing: 'border-box' }, [
            { text: 'Supercalifragilistic' },
            { text: 'Short' },
        ]);
        document.body.appendChild(mm0);
        const repMm0 = bro.verify.proveLayout(mm0, { widthRange: [200, 800], checkTextOverflow: false, checkMedia: false });
        assert(repMm0.status === 'PROVEN', `repeat(2, minmax(0, 1fr)) must PROVEN, got ${JSON.stringify(repMm0)}`);
        for (const W of [200, 400, 800]) {
            assert(liveFailures(mm0, W, {}).length === 0, `minmax(0, 1fr) live failure at W=${W}`);
        }
        document.body.removeChild(mm0);

        const mm0Bad = withChildren({ display: 'grid', gridTemplateColumns: 'repeat(2, minmax(0, 1fr))', gap: '8px', width: '600px', boxSizing: 'border-box' }, [
            { minWidth: '220px' },
            {},
        ]);
        document.body.appendChild(mm0Bad);
        const repMm0Bad = bro.verify.proveLayout(mm0Bad, { widthRange: [300, 800], checkMedia: false });
        assert(repMm0Bad.status === 'COUNTEREXAMPLE', `minmax(0, 1fr) with min-width:220px child must refute at 300px, got ${JSON.stringify(repMm0Bad)}`);
        document.body.removeChild(mm0Bad);
        console.log('  [PASS] grid minmax(0, 1fr) & repeat(auto-fill, minmax(180px, 1fr)) differential');
    }

    // 2. Anonymous text flex item (e.g. inline-flex button with icon + text node)
    {
        const btn = makeEl('button', { display: 'inline-flex', gap: '6px', padding: '0 8px', boxSizing: 'border-box', width: '240px' });
        btn.appendChild(makeEl('span', { flexShrink: '0', width: '16px', height: '16px' }));
        btn.appendChild(document.createTextNode('Supercalifragilistic'));
        document.body.appendChild(btn);
        const repOk = bro.verify.proveLayout(btn, { widthRange: [260, 500], checkMedia: false });
        assert(repOk.status === 'PROVEN', `anonymous text flex button must PROVEN at [260,500], got ${JSON.stringify(repOk)}`);
        const repBad = bro.verify.proveLayout(btn, { widthRange: [60, 500], checkMedia: false });
        assert(repBad.status === 'COUNTEREXAMPLE', `anonymous text flex button must refute at 60px, got ${JSON.stringify(repBad)}`);
        document.body.removeChild(btn);
        console.log('  [PASS] anonymous text flex item differential');
    }

    // 3. flex: 1 (0% basis) stays monotone; text-overflow: ellipsis + overflow: hidden does not false-alarm
    {
        const bar = makeEl('div', { display: 'flex', gap: '8px', width: '600px', boxSizing: 'border-box' });
        const lbl = makeEl('span', { flex: '1', minWidth: '0', overflow: 'hidden', textOverflow: 'ellipsis', whiteSpace: 'nowrap' },
            'VeryLongUnbreakableFilenameThatTruncatesWithEllipsis.tar.gz');
        const btn = makeEl('span', { flex: '0 0 60px' }, 'OK');
        bar.appendChild(lbl);
        bar.appendChild(btn);
        document.body.appendChild(bar);
        const rep = bro.verify.proveLayout(bar, { widthRange: [200, 800], checkMedia: false });
        assert(rep.status === 'PROVEN', `flex:1 + ellipsis statusbar must PROVEN, got ${JSON.stringify(rep)}`);
        document.body.removeChild(bar);
        console.log('  [PASS] flex:1 (0% basis) monotonicity + ellipsis truncation');
    }

    // 4. Block root with position: absolute inset-0 full-bleed flex child traverses nested containers
    {
        const host = makeEl('div', { display: 'block', position: 'relative', width: '800px', height: '200px', boxSizing: 'border-box' });
        const frame = makeEl('div', { position: 'absolute', left: '0px', right: '0px', top: '0px', bottom: '0px', display: 'flex', flexDirection: 'column' });
        const row = withChildren({ display: 'flex', gap: '8px' }, [{ flex: '0 0 250px' }, { flex: '0 0 250px' }]);
        frame.appendChild(row);
        host.appendChild(frame);
        document.body.appendChild(host);
        const rep = bro.verify.proveLayout(host, { widthRange: [360, 900], recursive: true, checkMedia: false });
        assert(rep.status === 'COUNTEREXAMPLE' && rep.checkedContainers >= 2,
            `block root with inset-0 frame must traverse nested row and find overflow, got ${JSON.stringify(rep)}`);
        const repNoRec = bro.verify.proveLayout(host, { widthRange: [360, 900], recursive: false, checkMedia: false });
        assert(repNoRec.status === 'UNSUPPORTED', `non-flex/grid root with recursive:false must be UNSUPPORTED, got ${JSON.stringify(repNoRec)}`);
        document.body.removeChild(host);
        console.log('  [PASS] block root + position:absolute inset-0 traversal');
    }

    // 5. Adversarial Reviewer L soundness regressions (CRITICAL-1..4, MAJOR-1..4)
    {
        // [C1a] position:fixed inside fixed-width parent must be UNSUPPORTED (never false PROVEN)
        const fixedWrap = makeEl('div', { display: 'block', width: '1280px' });
        const fixedBar = withChildren({ position: 'fixed', left: '0px', right: '0px', display: 'flex' }, [
            { flex: '0 0 500px' }, { flex: '0 0 500px' },
        ]);
        fixedWrap.appendChild(fixedBar);
        document.body.appendChild(fixedWrap);
        const repFixed = bro.verify.proveLayout(fixedWrap, { widthRange: [320, 1440], recursive: true, checkMedia: false });
        assert(repFixed.status === 'UNSUPPORTED', `position:fixed inside fixed-width block must be UNSUPPORTED, got ${JSON.stringify(repFixed)}`);
        document.body.removeChild(fixedWrap);

        // [C1b] position:absolute inside position:static parent must be UNSUPPORTED
        const staticWrap = makeEl('div', { display: 'block', position: 'static', width: '1280px' });
        const absBar = withChildren({ position: 'absolute', left: '0px', right: '0px', display: 'flex' }, [
            { flex: '0 0 500px' }, { flex: '0 0 500px' },
        ]);
        staticWrap.appendChild(absBar);
        document.body.appendChild(staticWrap);
        const repStaticAbs = bro.verify.proveLayout(staticWrap, { widthRange: [320, 1440], recursive: true, checkMedia: false });
        assert(repStaticAbs.status === 'UNSUPPORTED', `position:absolute inside static block must be UNSUPPORTED, got ${JSON.stringify(repStaticAbs)}`);
        document.body.removeChild(staticWrap);

        // [C2a] Anonymous text in column flex (both definite-width and auto-width stretched) & white-space:nowrap row flex
        const colTxt = makeEl('div', { display: 'flex', flexDirection: 'column', width: '400px' }, 'Supercalifragilisticexpialidocious');
        document.body.appendChild(colTxt);
        const repColTxt = bro.verify.proveLayout(colTxt, { widthRange: [50, 400], checkMedia: false });
        assert(repColTxt.status === 'COUNTEREXAMPLE' && repColTxt.violations.some((v) => v.kind === 'overflow'),
            `column flex (definite width) anonymous text must catch overflow at 50px, got ${JSON.stringify(repColTxt)}`);
        document.body.removeChild(colTxt);

        const colTxtAuto = makeEl('div', { display: 'flex', flexDirection: 'column' }, 'Supercalifragilisticexpialidocious');
        document.body.appendChild(colTxtAuto);
        const repColTxtAuto = bro.verify.proveLayout(colTxtAuto, { widthRange: [50, 400], checkMedia: false });
        assert(repColTxtAuto.status === 'COUNTEREXAMPLE' && repColTxtAuto.violations.some((v) => v.kind === 'text-overflow'),
            `column flex (auto width stretched) anonymous text must catch text-overflow at 50px, got ${JSON.stringify(repColTxtAuto)}`);
        document.body.removeChild(colTxtAuto);

        const nwTxt = makeEl('div', { display: 'flex', whiteSpace: 'nowrap', width: '400px' }, 'Alpha Beta Gamma Delta Epsilon Zeta');
        document.body.appendChild(nwTxt);
        const repNwTxt = bro.verify.proveLayout(nwTxt, { widthRange: [80, 400], checkMedia: false });
        assert(repNwTxt.status === 'COUNTEREXAMPLE' && repNwTxt.violations.some((v) => v.kind === 'text-overflow'),
            `white-space:nowrap anonymous text must catch text-overflow at 80px, got ${JSON.stringify(repNwTxt)}`);
        document.body.removeChild(nwTxt);

        // [C2b] Anonymous text in grid matches htmlayout width and catches narrow-track text-overflow
        const gTxt = makeEl('div', { display: 'grid', gridTemplateColumns: 'minmax(0, 1fr) minmax(0, 1fr)', width: '600px' });
        gTxt.appendChild(document.createTextNode('Supercalifragilistic'));
        gTxt.appendChild(makeEl('div', { height: '20px' }, 'ok'));
        document.body.appendChild(gTxt);
        const repGTxt = bro.verify.proveLayout(gTxt, { widthRange: [80, 600], checkMedia: false });
        assert(repGTxt.status === 'COUNTEREXAMPLE', `grid anonymous text must catch text-overflow at 80px, got ${JSON.stringify(repGTxt)}`);
        document.body.removeChild(gTxt);

        // [C3] width:0% on grid item in 1fr track must remain UNSUPPORTED (not false PROVEN)
        const g0 = makeEl('div', { display: 'grid', gridTemplateColumns: '1fr 1fr', width: '600px' });
        g0.appendChild(makeEl('div', { width: '0%', height: '20px' }, 'Supercalifragilisticexpialidocious'));
        g0.appendChild(makeEl('div', { width: '100px', height: '20px' }));
        document.body.appendChild(g0);
        const repG0 = bro.verify.proveLayout(g0, { widthRange: [200, 600], checkTextOverflow: false, checkMedia: false });
        assert(repG0.status === 'UNSUPPORTED', `width:0% in 1fr grid track must be UNSUPPORTED, got ${JSON.stringify(repG0)}`);
        document.body.removeChild(g0);

        // [C4a] Block root with % padding must be UNSUPPORTED (never false PROVEN)
        const pctBlk = makeEl('div', { display: 'block', padding: '0 25%', width: '200px' });
        pctBlk.appendChild(withChildren({ display: 'flex' }, [{ flex: '0 0 250px' }]));
        document.body.appendChild(pctBlk);
        const repPctBlk = bro.verify.proveLayout(pctBlk, { widthRange: [400, 600], recursive: true, checkMedia: false });
        assert(repPctBlk.status === 'UNSUPPORTED', `block root with % padding must be UNSUPPORTED, got ${JSON.stringify(repPctBlk)}`);
        document.body.removeChild(pctBlk);

        // [C4b] Plain block root with zero flex/grid containers must be UNSUPPORTED (never vacuous PROVEN)
        const emptyBlk = makeEl('div', { display: 'block', width: '400px' });
        emptyBlk.appendChild(makeEl('div', { width: '600px', height: '20px' }));
        document.body.appendChild(emptyBlk);
        const repEmptyBlk = bro.verify.proveLayout(emptyBlk, { widthRange: [300, 600], recursive: true, checkMedia: false });
        assert(repEmptyBlk.status === 'UNSUPPORTED', `plain block with 0 flex/grid containers must be UNSUPPORTED, got ${JSON.stringify(repEmptyBlk)}`);
        document.body.removeChild(emptyBlk);

        // [M1] minmax(300px, 200px) & [M2] minmax(100px, 0fr) must be UNSUPPORTED; auto-fit N < k PROVEN
        const invMm = withChildren({ display: 'grid', gridTemplateColumns: 'repeat(auto-fill, minmax(300px, 200px))', width: '300px' }, [{}, {}]);
        document.body.appendChild(invMm);
        assert(bro.verify.proveLayout(invMm, { widthRange: [300, 600], checkMedia: false }).status === 'UNSUPPORTED', 'minmax(300px,200px) must be UNSUPPORTED');
        document.body.removeChild(invMm);

        const zeroFr = withChildren({ display: 'grid', gridTemplateColumns: 'minmax(100px, 0fr)', width: '300px' }, [{}]);
        document.body.appendChild(zeroFr);
        assert(bro.verify.proveLayout(zeroFr, { widthRange: [100, 300], checkMedia: false }).status === 'UNSUPPORTED', '0fr must be UNSUPPORTED');
        document.body.removeChild(zeroFr);

        const afit = withChildren({ display: 'grid', gridTemplateColumns: 'repeat(auto-fit, minmax(150px, 1fr))', gap: '8px', width: '900px' }, [{}, {}]);
        document.body.appendChild(afit);
        const repAfit = bro.verify.proveLayout(afit, { widthRange: [200, 900], checkMedia: false });
        assert(repAfit.status === 'PROVEN', `auto-fit N=2 < k=5 must PROVEN, got ${JSON.stringify(repAfit)}`);
        for (const W of [200, 308, 309, 600, 900]) {
            assert(liveFailures(afit, W, {}).length === 0, `auto-fit live failure at W=${W}`);
        }
        document.body.removeChild(afit);
        console.log('  [PASS] Adversarial Reviewer L soundness regressions (C1-C4, M1-M4)');
    }

    // [M25] Live CEGIS repairLayout conformance: every repaired container must verify PROVEN
    //       AND produce 0/41 live htmlayout failures across the entire width range!
    const repairCases = [
        {
            name: 'repair overflowing flex row',
            build: () => withChildren({ display: 'flex', gap: '8px', width: '600px', boxSizing: 'border-box' }, [
                { flex: '0 0 260px' },
                { flex: '0 0 260px' },
                { flex: '0 0 260px' },
            ]),
            opts: { widthRange: [360, 1000], checkTextOverflow: false, checkMedia: false },
        },
        {
            name: 'repair fixed grid overflow',
            build: () => withChildren({ display: 'grid', gridTemplateColumns: 'repeat(3, 220px)', gap: '8px', width: '700px', boxSizing: 'border-box' }, [
                {}, {}, {},
            ]),
            opts: { widthRange: [360, 1000], minItemWidth: 60, checkTextOverflow: false, checkMedia: false },
        },
    ];
    for (const rc of repairCases) {
        const el = rc.build();
        document.body.appendChild(el);
        const before = bro.verify.proveLayout(el, rc.opts);
        assert(before.status === 'COUNTEREXAMPLE', `${rc.name}: expected initial COUNTEREXAMPLE, got ${before.status}`);
        const rep = bro.verify.repairLayout(el, rc.opts);
        if (!(rep.proven === true && rep.remainingViolations === 0)) {
            emitFormalCex({
                kind: 'layout-repair-incomplete',
                caseName: rc.name,
                remainingViolations: rep.remainingViolations,
                iterations: rep.iterations,
                summary: `${rc.name}: repairLayout did not reach PROVEN (remaining=${rep.remainingViolations})`,
            });
        }
        assert(rep.proven === true && rep.remainingViolations === 0,
            `${rc.name}: repairLayout must reach PROVEN, got ${JSON.stringify(rep)}`);
        const after = bro.verify.proveLayout(el, rc.opts);
        assert(after.status === 'PROVEN', `${rc.name}: re-proof after apply must be PROVEN, got ${after.status}`);
        for (let k = 0; k <= 40; ++k) {
            const W = rc.opts.widthRange[0] + (rc.opts.widthRange[1] - rc.opts.widthRange[0]) * k / 40;
            const live = liveFailures(el, W, rc.opts);
            if (live.length > 0) {
                emitFormalCex({
                    kind: 'layout-repaired-live-failure',
                    caseName: rc.name,
                    counterexampleWidth: W,
                    liveKinds: live.map((x) => x.kind),
                    summary: `${rc.name}: repaired layout failed live at W=${W}`,
                });
            }
            assert(live.length === 0, `${rc.name}: repaired layout failed live at W=${W}: ${JSON.stringify(live.map((x) => x.kind))}`);
        }
        document.body.removeChild(el);
        console.log(`  [REPAIRED+LIVE-OK] ${rc.name} (${rep.iterations} iter(s), 0/41 live failures)`);
    }
}

assert(proven >= 3 && refuted >= 5, `expected a mix of verdicts: proven=${proven} refuted=${refuted} unsupported=${unsupported}`);
console.log(`test_verify_layout_differential OK (proven=${proven} refuted=${refuted} unsupported=${unsupported})`);
