// An elements panel's work on styles: rules with where they stand in their
// sheet and what is around them, edited live, states forced, and which rules
// are used.

const { launch, page, until, fixture } = require('./cdp_client.js');

const served = launch(fixture);
const c = page(served);
c.call('CSS.enable');
const linked = c.event('CSS.styleSheetAdded', (p) => p.header.sourceURL.endsWith('style.css')).params.header;

// A sheet with a rule of each kind, and what they are for.
const css = `/* the lab */
@layer base, late;
@layer late { #lab b { color: rgb(1, 1, 1); } }
@layer base { #lab b { color: rgb(2, 2, 2) !important; } }
#lab {
  container: lab / inline-size;
  width: 400px;
  /* height: 7px; */
  margin: 1px 2px;
  & b { font-weight: 400; }
  &:hover b { font-style: italic; }
}
@container lab (min-width: 300px) { b { letter-spacing: 3px; } }
@container lab (min-width: 500px) { b { letter-spacing: 5px; } }
@supports (display: grid) { #lab > b { display: inline-block; } }
@keyframes pulse { from { opacity: 0.5; } to { opacity: 1; } }
#lab i { animation: pulse 9s paused; }
.unused { color: red; }
`;
c.value(`(() => { const s = document.createElement('style'); s.id = 'labcss'; s.textContent = ${JSON.stringify(css)};
    document.head.appendChild(s); const d = document.createElement('div'); d.id = 'lab'; d.innerHTML = '<b>bold</b><i>it</i>';
    document.body.appendChild(d); return document.getElementById('lab').offsetWidth; })()`);

const root = c.call('DOM.getDocument', { depth: -1 }).root;
const find = (selector) => c.call('DOM.querySelector', { nodeId: root.nodeId, selector }).nodeId;
const lab = find('#lab'), bold = find('#lab b');
const matched = (nodeId) => c.call('CSS.getMatchedStylesForNode', { nodeId });
const ruleOf = (nodeId, selector) => {
    const all = matched(nodeId).matchedCSSRules.map((m) => m.rule);
    const rule = all.find((r) => r.selectorList.text === selector);
    assert(rule, selector + ' among ' + all.map((r) => r.selectorList.text).join(' | '));
    return rule;
};
const computed = (selector, name) => c.value(`getComputedStyle(document.querySelector(${JSON.stringify(selector)})).getPropertyValue('${name}')`);
const cut = (text, r) => {
    const lines = text.split('\n'), at = (line, column) => lines.slice(0, line).reduce((n, l) => n + l.length + 1, 0) + column;
    return text.slice(at(r.startLine, r.startColumn), at(r.endLine, r.endColumn));
};

// ── What matches, and where it stands ──────────────────────────────────────
const sheetId = ruleOf(lab, '#lab').styleSheetId;
const textNow = () => c.call('CSS.getStyleSheetText', { styleSheetId: sheetId }).text;
{
    c.event('CSS.styleSheetAdded', (p) => p.header.styleSheetId === sheetId && p.header.isInline);
    assert(textNow() === css, 'the sheet as it was written');
    const rule = ruleOf(lab, '#lab');
    assert(cut(css, rule.selectorList.selectors[0].range) === '#lab', 'the selector\'s place');
    const width = rule.style.cssProperties.find((p) => p.name === 'width');
    assert(cut(css, width.range) === 'width: 400px;' && width.value === '400px', 'a declaration\'s: ' + cut(css, width.range));
    const off = rule.style.cssProperties.find((p) => p.name === 'height');
    assert(off.disabled && cut(css, off.range) === '/* height: 7px; */', 'one turned off');
    assert(rule.style.cssProperties.find((p) => p.name === 'margin').longhandProperties.some((p) => p.name === 'margin-left' && p.value === '2px'), 'a shorthand opened up');
    assert(!rule.style.cssText.includes('font-weight'), 'the rules inside it are their own');

    const all = matched(bold).matchedCSSRules.map((m) => m.rule);
    const texts = all.map((r) => r.selectorList.text);
    assert(texts.includes('& b') && !texts.includes('&:hover b'), 'nested rules: ' + texts.join(' | '));
    assert(all.find((r) => r.selectorList.text === '& b').nestingSelectors[0] === '#lab', 'and what they are in');
    const layers = all.filter((r) => r.layers.length).map((r) => r.layers[0].text);
    assert(layers.join() === 'base,late', 'layers, weakest first: ' + layers);
    const contained = all.filter((r) => r.containerQueries.length).map((r) => r.containerQueries[0]);
    assert(contained.length === 1 && contained[0].name === 'lab' && contained[0].text === 'lab (min-width: 300px)', 'the container that holds: ' + JSON.stringify(contained));
    until(() => computed('#lab b', 'letter-spacing') === '3px', 'the engine to have it so');
    assert(all.some((r) => r.supports.length && r.supports[0].text === '(display: grid)'), 'supports');
    const tree = c.call('CSS.getLayersForNode', { nodeId: bold }).rootLayer;
    assert(tree.subLayers.map((l) => l.name).join() === 'base,late' && tree.subLayers[0].order < tree.order, 'the layers: ' + JSON.stringify(tree));

    const frames = matched(find('#lab i')).cssKeyframesRules;
    assert(frames.length === 1 && frames[0].animationName.text === 'pulse' && frames[0].keyframes.map((k) => k.keyText.text).join() === 'from,to', 'its keyframes');
    assert(matched(bold).inherited.some((up) => up.matchedCSSRules.some((m) => m.rule.selectorList.text === '#lab')), 'what it may inherit from');
}

// ── Editing ────────────────────────────────────────────────────────────────
{
    const width = ruleOf(lab, '#lab').style.cssProperties.find((p) => p.name === 'width');
    const { styles } = c.call('CSS.setStyleTexts', { edits: [{ styleSheetId: sheetId, range: ruleOf(lab, '#lab').style.range,
        text: ruleOf(lab, '#lab').style.cssText.replace(width.text, 'width: 600px;') }] });
    assert(styles[0].cssProperties.find((p) => p.name === 'width').value === '600px', 'the style as it is now');
    c.event('CSS.styleSheetChanged', (p) => p.styleSheetId === sheetId);
    assert(textNow() === css.replace('400px', '600px'), 'the rest of the sheet as it was');
    assert(computed('#lab', 'width') === '600px', 'the page has it');
    until(() => computed('#lab b', 'letter-spacing') === '5px', 'the wider container\'s rule');

    // Two at once, one of them the element's own.
    const inline = matched(lab).inlineStyle;
    const both = c.call('CSS.setStyleTexts', { edits: [
        { styleSheetId: inline.styleSheetId, range: inline.range, text: 'top: 4px; /* left: 5px; */' },
        { styleSheetId: sheetId, range: ruleOf(bold, '& b').style.range, text: ' font-weight: 900; ' }] }).styles;
    assert(both.length === 2 && both[0].cssProperties.map((p) => p.name + !!p.disabled).join() === 'topfalse,lefttrue', 'its own style: ' + JSON.stringify(both[0].cssProperties));
    assert(computed('#lab b', 'font-weight') === '900' && c.value('document.getElementById("lab").style.top') === '4px', 'both are there');
    assert(c.ask('CSS.setStyleTexts', { edits: [{ styleSheetId: sheetId, range: { startLine: 900, startColumn: 0, endLine: 900, endColumn: 0 }, text: '' }] }).error, 'no such place');

    const renamed = c.call('CSS.setRuleSelector', { styleSheetId: sheetId,
        range: ruleOf(lab, '#lab').selectorList.selectors[0].range, selector: 'div#lab, #other' }).selectorList;
    assert(renamed.selectors.map((s) => s.text).join('|') === 'div#lab|#other', 'a selector');
    assert(computed('#lab', 'width') === '600px', 'which still matches');
    assert(c.ask('CSS.setRuleSelector', { styleSheetId: sheetId, range: ruleOf(lab, 'div#lab, #other').selectorList.selectors[0].range, selector: '..' }).error, 'one that is none');

    const now = textNow().split('\n');
    const end = { startLine: now.length - 1, startColumn: now[now.length - 1].length, endLine: now.length - 1, endColumn: now[now.length - 1].length };
    const added = c.call('CSS.addRule', { styleSheetId: sheetId, ruleText: '#lab b { text-indent: 8px; }', location: end }).rule;
    assert(added.style.cssProperties[0].name === 'text-indent' && computed('#lab b', 'text-indent') === '8px', 'a rule added');

    const query = matched(bold).matchedCSSRules.map((m) => m.rule).flatMap((r) => r.containerQueries).find((q) => q.text.includes('500px'));
    c.call('CSS.setContainerQueryText', { styleSheetId: sheetId, range: query.range, text: 'lab (min-width: 5000px)' });
    until(() => computed('#lab b', 'letter-spacing') === '3px', 'the condition changed');

    // The file's sheet, and one of the client's own.
    const p = ruleOf(find('#count'), 'p');
    assert(p.styleSheetId === linked.styleSheetId, 'the linked sheet');
    c.call('CSS.setStyleTexts', { edits: [{ styleSheetId: p.styleSheetId, range: p.style.range, text: ' color: rgb(9, 9, 9); ' }] });
    assert(computed('#end', 'color') === 'rgb(9, 9, 9)', 'it is edited too');
    const own = c.call('CSS.createStyleSheet', { frameId: root.frameId }).styleSheetId;
    c.call('CSS.setStyleSheetText', { styleSheetId: own, text: '/* mine */ #end { color: rgb(8, 8, 8) !important; }' });
    assert(computed('#end', 'color') === 'rgb(8, 8, 8)', 'a sheet of our own');
    assert(c.call('CSS.getStyleSheetText', { styleSheetId: own }).text.startsWith('/* mine */'), 'with its comment');
}

// ── States, and what is used ───────────────────────────────────────────────
{
    c.call('CSS.forcePseudoState', { nodeId: lab, forcedPseudoClasses: ['hover'] });
    until(() => computed('#lab b', 'font-style') === 'italic', 'hovered');
    ruleOf(bold, '&:hover b');
    c.call('CSS.forcePseudoState', { nodeId: lab, forcedPseudoClasses: [] });
    until(() => computed('#lab b', 'font-style') === 'normal', 'and not');

    assert(c.ask('CSS.takeCoverageDelta').error, 'nothing is tracked yet');
    c.call('CSS.startRuleUsageTracking');
    const text = textNow();
    const used = c.call('CSS.stopRuleUsageTracking').ruleUsage.filter((r) => r.styleSheetId === sheetId).map((r) => text.slice(r.startOffset, r.endOffset));
    assert(used.some((r) => r.startsWith('div#lab')) && !used.some((r) => r.startsWith('.unused')), 'the used ones: ' + used.map((r) => r.slice(0, 12)));

    c.value('document.getElementById("labcss").remove(), 0');
    c.event('CSS.styleSheetRemoved', (p) => p.styleSheetId === sheetId);
}

c.ws.close();
served.stop();
console.log('PASS test_cdp_styles');
