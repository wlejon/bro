// For the tests of what a file keeps when it is written again: compares two Office
// files part by part and element by element, and tells all that was lost at once.
const entities = { lt: '<', gt: '>', amp: '&', quot: '"', apos: "'" };
const decoded = (s) => s.replace(/&(#x[0-9a-fA-F]+|#\d+|\w+);/g, (m, e) => e[0] !== '#' ? entities[e] || m : String.fromCodePoint(e[1] === 'x' ? parseInt(e.slice(2), 16) : Number(e.slice(1))));
const attributes = (tag) => [...tag.matchAll(/\s([\w:.-]+)\s*=\s*(?:"([^"]*)"|'([^']*)')/g)].map((m) => [m[1], decoded(m[2] !== undefined ? m[2] : m[3])]);

// Every element as a line: those it is in, its attributes, and the text right inside it.
const elements = (xml) => {
    const out = [], open = [];
    for (const m of xml.matchAll(/<!--[\s\S]*?-->|<\?[\s\S]*?\?>|<!\[CDATA\[([\s\S]*?)\]\]>|<\/[^>]*>|<((?:[^>"']|"[^"]*"|'[^']*')*)>|([^<]+)/g)) {
        const top = open[open.length - 1];
        if (m[1] !== undefined || m[3] !== undefined) {
            if (top) top.text += m[1] !== undefined ? m[1] : decoded(m[3]);
        } else if (m[0].startsWith('</')) {
            open.pop();
        } else if (m[2] !== undefined) {
            const name = /^[^\s\/]+/.exec(m[2])[0], at = { path: (top ? top.path + '/' : '') + name, text: '', attrs: attributes(m[2]).filter(([k]) => !/^xmlns(:|$)/.test(k)).sort((a, b) => a[0] < b[0] ? -1 : 1) };
            out.push(at);
            if (!m[2].endsWith('/')) open.push(at);
        }
    }
    return out.map((e) => e.path + e.attrs.map(([k, v]) => ' ' + k + '="' + v + '"').join('') + (e.text.trim() ? ' says ' + JSON.stringify(e.text) : ''));
};
const isXml = (name) => /\.(xml|rels|vml)$/i.test(name);
const typeOf = (types, name) => (types.find((t) => t[0] === 'Override' && t[1].PartName === '/' + name) || types.find((t) => t[0] === 'Default' && String(t[1].Extension).toLowerCase() === name.slice(name.lastIndexOf('.') + 1).toLowerCase()) || [0, {}])[1].ContentType;
const typesOf = (z) => [...z.text('[Content_Types].xml').matchAll(/<(Default|Override)\b[^>]*>/g)].map((m) => [m[1], Object.fromEntries(attributes(m[0]))]);

// `lost` gathers what is told; `done` throws it, all of it.
const report = (title) => {
    const lost = [], say = (what, text) => lost.push(what + ': ' + (text.length > 300 ? text.slice(0, 300) + '...' : text));
    const self = {
        check(ok, what, text = 'is not so') { if (!ok) say(what, text); return !!ok; },
        equal(got, want, what) { self.check(JSON.stringify(got) === JSON.stringify(want), what, JSON.stringify(got) + ', not ' + JSON.stringify(want)); },
        // Goes on with the rest when `f` throws.
        attempt(what, f) { try { return f(); } catch (e) { say(what, 'threw ' + (e && e.stack || e)); } },
        refused(what, pattern, f) {
            let why = null;
            try { f(); } catch (e) { why = e.message; }
            self.check(why !== null && pattern.test(why), what, 'is to be refused with ' + pattern + ', and gave ' + (why === null ? 'no error' : "'" + why + "'"));
        },
        // That the file `z` has all of `source`: every part, its type, its relationships and
        // each element of it. `but`: [part, element] patterns of what is meant to change.
        kept(what, source, z, but = []) {
            const may = (part, element) => but.some(([p, e]) => p.test(part) && (!e || e.test(element))), had = typesOf(source), has = typesOf(z);
            for (const name of source.names()) {
                if (name.endsWith('/') || name === '[Content_Types].xml' || may(name, '')) continue;
                if (!z.has(name)) {
                    say(what, 'the part ' + name + ' is gone');
                    continue;
                }
                if (!name.endsWith('.rels') && typeOf(had, name) !== typeOf(has, name)) say(what, name + ' is of the type ' + typeOf(has, name) + ', not ' + typeOf(had, name));
                if (!isXml(name)) {
                    const a = source.read(name), b = z.read(name);
                    if (a.length !== b.length || a.some((x, i) => x !== b[i])) say(what, 'the bytes of ' + name + ' are others');
                    continue;
                }
                // Relationships by what they lead to, however that is written; nothing names
                // those of the file itself by their ids.
                const plain = (list) => !name.endsWith('.rels') ? list : list.map((e) => (name === '_rels/.rels' ? e.replace(/ Id="[^"]*"/, '') : e).replace(/ Target="[^"]*?([^"\/]*)"/, ' Target="$1"'));
                const now = new Map();
                for (const e of plain(elements(z.text(name)))) now.set(e, (now.get(e) || 0) + 1);
                for (const e of plain(elements(source.text(name)))) {
                    if (now.get(e)) now.set(e, now.get(e) - 1);
                    else if (!may(name, e)) say(what, name + ' lost ' + e);
                }
            }
            self.sound(what, z);
        },
        // That a file is one Office opens: XML that is well formed, ids that lead somewhere.
        sound(what, z) {
            const names = new Set(z.names().map((n) => n.toLowerCase())), types = typesOf(z);
            for (const name of z.names()) {
                if (name !== '[Content_Types].xml' && !name.endsWith('/') && !typeOf(types, name)) say(what, name + ' has no type');
                if (!isXml(name)) continue;
                if (!name.endsWith('.vml') && new DOMParser().parseFromString(z.text(name), 'application/xml').querySelector('parsererror')) say(what, name + ' is not well formed');
                if (name.endsWith('.rels') || name === '[Content_Types].xml') continue;
                const at = name.lastIndexOf('/') + 1, rels = name.slice(0, at) + '_rels/' + name.slice(at) + '.rels', ids = new Set();
                for (const m of z.has(rels) ? z.text(rels).matchAll(/<Relationship\b[^>]*>/g) : []) {
                    const a = Object.fromEntries(attributes(m[0]));
                    if (ids.has(a.Id)) say(what, rels + ' has ' + a.Id + ' twice');
                    ids.add(a.Id);
                    if (a.TargetMode === 'External' || a.Target.startsWith('#')) continue;
                    const steps = [];
                    for (const s of (a.Target.startsWith('/') ? a.Target.slice(1) : name.slice(0, at) + a.Target).split('/')) s === '..' ? steps.pop() : steps.push(s);
                    if (!names.has(steps.join('/').toLowerCase())) say(what, rels + ' leads to ' + steps.join('/') + ', which is not there');
                }
                for (const m of z.text(name).matchAll(/\br:(id|embed|link|pict|dm|lo|qs|cs)="([^"]+)"/g)) if (!ids.has(m[2])) say(what, name + ' names ' + m[2] + ', which has no relationship');
            }
        },
        done() {
            if (lost.length) throw new Error(title + ': ' + lost.length + ' lost or wrong\n  ' + lost.join('\n  '));
            console.log(title + ' ok');
        },
    };
    return self;
};
module.exports = { report, elements };
