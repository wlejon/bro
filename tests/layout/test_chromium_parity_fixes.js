// Regression tests for Chromium layout & visual parity fixes:
// 1. Collapsed table border CSS2.1 §17.6.2.1 conflict resolution & outer alignment
// 2. SVG percentage lengths (<rect width="100%" height="100%">)
// 3. CSS 2.1 Appendix E layer-5 float stacking above following sibling blocks
// 4. Form intrinsic sizing (integer line-box height on input & textarea cols gutter)

const root = document.getElementById('root');

function pixelAt(x, y) {
    return getPixel(Math.round(x), Math.round(y));
}

// 1. Collapsed table: cell border beats equal-width table border (#c00000 vs #0000c0),
// and outer border stays flush inside the table's border-box (not shifted outward).
root.innerHTML =
    '<div style="background:#ffffff;padding:20px">' +
    '<table id="tbl" style="border-collapse:collapse;border:6px solid #0000c0;width:200px">' +
    '<tr><td id="c0" style="border:6px solid #c00000;height:40px;background:#ffffff"></td></tr>' +
    '</table></div>';
flush();
const tr = document.getElementById('tbl').getBoundingClientRect();
// Outside left of table must remain white (no outward half-border bleed)
const outsidePx = pixelAt(tr.left - 2, tr.top + 20);
assert(outsidePx.r > 240 && outsidePx.g > 240 && outsidePx.b > 240,
       'collapsed table outer border must not bleed outside table left edge: ' + JSON.stringify(outsidePx));
// Inside outer left border must be cell red (#c00000 beats equal-width table blue)
const borderPx = pixelAt(tr.left + 2, tr.top + 20);
assert(borderPx.r > 150 && borderPx.b < 40,
       'equal-width cell border must beat table border per CSS2.1 §17.6.2.1: ' + JSON.stringify(borderPx));

// 2. SVG <rect width="100%" height="100%"> fills full 200x100 viewport (not 100x100)
root.innerHTML =
    '<div style="background:#ffffff;padding:10px">' +
    '<svg id="s" width="200" height="100"><rect width="100%" height="100%" fill="#00a000"/></svg>' +
    '</div>';
flush();
const sr = document.getElementById('s').getBoundingClientRect();
const rightHalfPx = pixelAt(sr.left + 180, sr.top + 50);
assert(rightHalfPx.g > 130 && rightHalfPx.r < 30 && rightHalfPx.b < 30,
       'SVG rect 100% width must cover right half of 200x100 svg: ' + JSON.stringify(rightHalfPx));

// 3. Float paint order (Appendix E layer 5): overflowing float paints ABOVE
// following sibling block background.
root.innerHTML =
    '<div style="background:#ffffff;width:300px">' +
    '<div style="height:20px"><div id="fl" style="float:left;width:80px;height:80px;background:#e06000"></div></div>' +
    '<div id="sib" style="height:80px;background:#4020a0"></div>' +
    '</div>';
flush();
const flr = document.getElementById('fl').getBoundingClientRect();
const overlapPx = pixelAt(flr.left + 40, flr.top + 50);
assert(overlapPx.r > 180 && overlapPx.b < 40,
       'overflowing float must paint above following sibling block background: ' + JSON.stringify(overlapPx));

// 4. Form intrinsic sizing: integer line-box height on input & wider textarea cols
root.innerHTML =
    '<div style="font-family:sans-serif;font-size:16px">' +
    '<input id="inp" type="text">' +
    '<textarea id="ta" rows="3" cols="20" style="font-family:monospace;font-size:14px"></textarea>' +
    '</div>';
flush();
const ir = document.getElementById('inp').getBoundingClientRect();
const tar = document.getElementById('ta').getBoundingClientRect();
assert(Math.abs(ir.height - Math.round(ir.height)) < 0.01,
       'input height should use integer-rounded line metrics, got ' + ir.height);
// One character of the textarea's own font, whichever monospace this machine has.
const probe = document.createElement("span");
probe.style.cssText = "font-family:monospace;font-size:14px;white-space:pre";
probe.textContent = "0".repeat(20);
root.appendChild(probe);
flush();
const wantW = 20 * Math.ceil(probe.getBoundingClientRect().width / 20 - 0.001) + 16;
assert(tar.width >= wantW, "textarea cols=20 width should use ceil(charW)+16 gutter (" + wantW + "), got " + tar.width);

root.innerHTML = '';
