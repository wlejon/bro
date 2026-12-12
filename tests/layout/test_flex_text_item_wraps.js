// A text node in a flex row is an anonymous flex item: shrunk below its one
// line (a chip beside it, a row narrower than both), it wraps onto more lines
// and the row grows, rather than running on under its neighbour.

const root = document.getElementById('root');
root.innerHTML =
    '<div style="width:200px"><div id="row" style="display:flex;align-items:center;gap:4px;font-size:12px">' +
    'Contract met: extract with three grades to collect' +
    '<span id="chip" style="display:inline-flex;white-space:nowrap">T2 Payload</span></div></div>' +
    '<div style="width:200px"><div id="ref" style="display:flex;align-items:center;gap:4px;font-size:12px">' +
    '<span id="refText">Contract met: extract with three grades to collect</span>' +
    '<span style="display:inline-flex;white-space:nowrap">T2 Payload</span></div></div>' +
    '<div style="width:600px"><div id="wide" style="display:flex;font-size:12px">one short line<span>X</span></div></div>';
flush();

const row = document.getElementById('row').getBoundingClientRect();
const ref = document.getElementById('ref').getBoundingClientRect();
const one = document.getElementById('wide').getBoundingClientRect();
assert(row.height > one.height * 1.5, `the shrunk text wraps and the row grows: ${row.height} vs one line ${one.height}`);
assert(Math.abs(row.height - ref.height) < 1, `as tall as the same text in a span: ${row.height} vs ${ref.height}`);

// The text's lines end before the chip starts.
const chip = document.getElementById('chip').getBoundingClientRect();
const range = document.createRange();
range.selectNodeContents(document.getElementById('row').firstChild);
for (const r of range.getClientRects())
    assert(r.right <= chip.left + 0.5, `a line ends at ${r.right}, past the chip at ${chip.left}`);

root.innerHTML = '';
