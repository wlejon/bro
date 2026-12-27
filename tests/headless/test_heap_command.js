// `bro-ctl heap` (docs/agent-control.md): what is on the heap, what there is
// more of than at a mark, and the way to it.

function run() {
    var id = controlCommand.apply(null, arguments);
    for (var i = 0; i < 100; i++) {
        var r = controlResult(id);
        if (r) return r;
        advanceTime(16);
    }
    throw new Error('no reply to ' + Array.prototype.join.call(arguments, ' '));
}

class LeakedTrack { constructor(i) { this.samples = new Float32Array(256); this.i = i; } }
globalThis.player = { cache: new Map() };

assert(!run('heap', '--since').ok, 'there is no mark yet');
var all = run('heap', '--limit=5');
assert(all.ok && /objects/.test(all.payload) && /what would free the most/.test(all.payload), 'the heap: ' + all.payload);
assert(run('heap', '--mark').ok, 'a mark');
for (var i = 0; i < 40; i++) player.cache.set('track ' + i, new LeakedTrack(i));

var grown = run('heap', '--since');
assert(grown.ok, grown.payload);
var line = grown.payload.split('\n').findIndex(function (l) { return /LeakedTrack/.test(l) && /\+40/.test(l); });
assert(line >= 0, 'forty more of them:\n' + grown.payload);
var way = grown.payload.split('\n')[line + 1];
assert(/\.player/.test(way) && /\.cache \(Map\)/.test(way) && /\.get\("track \d+"\) \(LeakedTrack\)/.test(way), 'and the way to one: ' + way);

player.cache.clear();
// The last one made may still be in a stack slot: the report then says so.
var after = run('heap', '--since').payload, lines = after.split('\n');
lines.forEach(function (l, i) {
    if (/^ +\+.* LeakedTrack$/.test(l)) assert(/\+1 /.test(l) && /kept by the stack/.test(lines[i + 1]), 'one at most, on the stack:\n' + after);
});
assert(!/\.player.*LeakedTrack/.test(after), 'gone once nothing holds them:\n' + after);
console.log('PASS test_heap_command');
