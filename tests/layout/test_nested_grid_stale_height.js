// A grid in a block that an outer grid lays out more than once in a pass: the
// block re-visits the inner grid, and its box must not carry an earlier
// visit's height in as a decision. It did: the inner grid's auto row stretched
// to a height measured at another width, and a code listing sat over empty
// lines. The inner grid's height must be its content's: the height it has
// with its row held to the start.

const root = document.getElementById('root');
root.innerHTML =
    '<style>' +
    '.hangar { width: 1240px; }' +
    '.cols { display: grid; grid-template-columns: 1.5fr 1fr; gap: 16px; }' +
    'section { border: 1px solid #333; padding: 16px; }' +
    '.program { display: grid; grid-template-columns: 1.2fr 1fr; gap: 10px; }' +
    '.program pre { margin: 0; padding: 10px; font: 11px/1.5 monospace; white-space: pre-wrap; max-height: 240px; overflow: auto; }' +
    '.fills { display: flex; flex-direction: column; gap: 2px; }' +
    '.fill-row { display: flex; align-items: center; gap: 4px; }' +
    '.part { display: inline-flex; gap: 5px; align-items: baseline; padding: 3px 8px; white-space: nowrap; }' +
    '.actions { display: flex; gap: 10px; justify-content: center; margin-top: 14px; }' +
    '.tall { height: 640px; }' +
    '</style>' +
    '<div class="hangar"><div class="cols">' +
    '<section><h2>Workshop</h2><div class="program" id="program"><pre>' +
    'gear Lancer\nchassis chassis.light\nparts beam=emitter.beam lock=sensor.lock lens=lens.focus\non fire:\n' +
    '  if target != 0 then beam.pulse(target, 60); stop\n  if lock.has then beam.pulse(lock.target, 60)\n' +
    'every 10:\n  if lock.has and core.frac &gt; 30% then beam.pulse(lock.target, 25)\n</pre>' +
    '<div class="fills">' +
    ['chassis', 'beam', 'lock', 'lens'].map((a) => `<div class="fill-row"><span>${a}</span><span class="part"><b>T1</b> Part</span> free</div>`).join('') +
    '</div></div>' +
    '<div class="actions"><button>Deploy</button><button>Starter</button></div></section>' +
    '<section><div class="tall" id="tall">stash</div></section>' +
    '</div></div>';
flush();

const program = document.getElementById('program');
const h = () => program.getBoundingClientRect().height;
const first = h();
document.getElementById('tall').style.height = '641px';
flush();
const relaid = h();
program.style.alignContent = 'start';
flush();
const content = h();
console.log(JSON.stringify({ first, relaid, content }));
assert(Math.abs(first - content) < 0.5, `first layout: the inner grid is its content's height (${first} vs ${content})`);
assert(Math.abs(relaid - content) < 0.5, `after a relayout too (${relaid} vs ${content})`);
console.log('test_nested_grid_stale_height: OK');
