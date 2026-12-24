// Writes src/render/bidi_data.h from the Unicode Character Database:
//   bronze run scripts/gen-bidi-data.js <directory with DerivedBidiClass.txt and BidiBrackets.txt>
// (https://www.unicode.org/Public/<version>/ucd/, the first under extracted/).

const dir = Bronze.args[Bronze.args.length - 1];
const read = (f) => Bronze.fs.readText(dir + '/' + f);
const LONG = {
    Left_To_Right: 'L', Right_To_Left: 'R', Arabic_Letter: 'AL', European_Terminator: 'ET',
};
const CLASSES = ['L', 'R', 'AL', 'EN', 'ES', 'ET', 'AN', 'CS', 'NSM', 'BN', 'B', 'S', 'WS', 'ON',
    'LRE', 'LRO', 'RLE', 'RLO', 'PDF', 'LRI', 'RLI', 'FSI', 'PDI'];

const text = read('DerivedBidiClass.txt');
const version = /DerivedBidiClass-([\d.]+)\.txt/.exec(text)[1];
const of = new Uint8Array(0x110000);
const lines = text.split('\n');
function put(range, name) {
    const [a, b] = range.trim().split('..').map((h) => parseInt(h, 16));
    const c = CLASSES.indexOf(LONG[name] || name);
    if (c < 0) throw new Error('no class ' + name);
    of.fill(c, a, (b === undefined ? a : b) + 1);
}
for (const l of lines) {
    const m = /^# @missing: ([0-9A-F.]+); (\w+)/.exec(l);
    if (m) put(m[1], m[2]);
}
for (const l of lines) {
    const m = /^([0-9A-F.]+)\s*; (\w+)/.exec(l);
    if (m) put(m[1], m[2]);
}
const runs = [];
for (let c = 0; c < of.length; ++c) if (c === 0 || of[c] !== of[c - 1]) runs.push((c << 5 | of[c]) >>> 0);

const brackets = [];
for (const l of read('BidiBrackets.txt').split('\n')) {
    const m = /^([0-9A-F]+); ([0-9A-F]+); ([oc])/.exec(l);
    if (m) brackets.push([parseInt(m[1], 16), parseInt(m[2], 16), m[3]]);
}
brackets.sort((a, b) => a[0] - b[0]);

const rows = (items, per) => {
    let s = '';
    for (let k = 0; k < items.length; k += per) s += '    ' + items.slice(k, k + per).join(', ') + ',\n';
    return s;
};
const hex = (v) => '0x' + v.toString(16);
Bronze.fs.writeText('src/render/bidi_data.h', `#pragma once

// Unicode ${version}'s bidirectional classes and paired brackets, written by
// scripts/gen-bidi-data.js.

#include <cstdint>

namespace bro::render::bidi {

enum class Class : uint8_t { ${CLASSES.join(', ')} };

// The code points where the class changes: the first of a run << 5 | its class.
inline constexpr uint32_t kClassRuns[] = {
${rows(runs.map(hex), 12)}};

struct Bracket {
    uint16_t is, other;
    bool opens;
};
inline constexpr Bracket kBrackets[] = {
${rows(brackets.map(([a, b, t]) => `{${hex(a)}, ${hex(b)}, ${t === 'o'}}`), 4)}};

} // namespace bro::render::bidi
`);
console.log(`Unicode ${version}: ${runs.length} runs, ${brackets.length} brackets`);
