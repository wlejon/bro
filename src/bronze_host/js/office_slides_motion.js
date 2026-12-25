// How a slide of bro.slides comes and how what is on it does (docs/slides-api.js):
// `transition` is the slide's p:transition, `builds` are the main sequence of its
// p:timing. What the names here do not cover stays in the file as XML.

(function () {
    const office = globalThis.__bro_office;
    const { el, kids, kid, path, tie, tied, sig } = office;
    const P14 = 'http://schemas.microsoft.com/office/powerpoint/2010/main', P159 = 'http://schemas.microsoft.com/office/powerpoint/2015/09/main';
    const MC = 'http://schemas.openxmlformats.org/markup-compatibility/2006';
    const local = (name) => name.slice(name.indexOf(':') + 1);
    const time = (v, what) => {
        if (typeof v !== 'number' || !Number.isFinite(v) || v < 0) throw new RangeError('slides: ' + what + ' is a number of milliseconds');
        return Math.round(v);
    };
    const only = (o, names, what) => {
        for (const k in o) if (!names.includes(k)) throw new TypeError('slides: ' + what + ' has ' + names.join(', ') + "; not '" + k + "'");
    };

    // ---- transitions -----------------------------------------------------------------

    const SIDES = { left: 'l', right: 'r', up: 'u', down: 'd' }, CORNERS = { ...SIDES, 'left-up': 'lu', 'right-up': 'ru', 'left-down': 'ld', 'right-down': 'rd' };
    const INOUT = { in: 'in', out: 'out' };
    // By name: the element, and the directions it goes in, the usual one first.
    const WAYS = {
        fade: ['p:fade'], cut: ['p:cut'], push: ['p:push', SIDES], wipe: ['p:wipe', SIDES], cover: ['p:cover', CORNERS], uncover: ['p:pull', CORNERS], split: ['p:split', INOUT, 'out'], zoom: ['p:zoom', INOUT, 'out'],
        dissolve: ['p:dissolve'], circle: ['p:circle'], diamond: ['p:diamond'], plus: ['p:plus'], wedge: ['p:wedge'], random: ['p:random'], move: ['morph'],
    };
    const NAMES = Object.fromEntries(Object.entries(WAYS).map(([k, [name]]) => [local(name), k]));

    const transitionXml = (given) => {
        if (given === undefined || given === null || given === 'none') return '';
        const t = typeof given === 'string' ? { type: given } : given;
        only(t, ['type', 'direction', 'duration', 'advance', 'click'], 'a transition');
        const type = t.type === undefined ? 'none' : t.type, way = Object.prototype.hasOwnProperty.call(WAYS, type) ? WAYS[type] : null;
        // One read from a file, of a kind there is no name for, is not made in another.
        const from = tied(t);
        if (!way && from && from.type === type) return '';
        if (!way && type !== 'none') throw new TypeError('slides: a transition is none, ' + Object.keys(WAYS).join(', ') + "; not '" + type + "'");
        const ways = way && way[1], usual = way && (way[2] || 'left'), to = t.direction === undefined ? usual : t.direction;
        if (t.direction !== undefined && !(ways && Object.prototype.hasOwnProperty.call(ways, t.direction))) throw new TypeError("slides: the transition '" + type + "' goes " + (ways ? Object.keys(ways).join(', ') : 'in no direction') + "; not '" + t.direction + "'");
        const ms = t.duration === undefined ? undefined : time(t.duration, "a transition's duration");
        const attrs = { spd: ms === undefined ? type === 'move' ? 'slow' : 'med' : ms <= 500 ? 'fast' : ms <= 750 ? 'med' : 'slow', advClick: t.click === false ? '0' : undefined, advTm: t.advance === undefined ? undefined : String(time(t.advance, 'advance')) };
        const inner = !way || type === 'move' ? '' : el(way[0], ways ? { dir: ways[to] } : {});
        if (type !== 'move' && ms === undefined) return el('p:transition', attrs, inner);
        // The time in milliseconds, and going from place to place, are later than the format.
        const exact = { ...attrs, 'p14:dur': String(ms === undefined ? 1000 : ms) };
        const choice = type === 'move' ? el('mc:Choice', { 'xmlns:p159': P159, 'xmlns:p14': P14, Requires: 'p159' }, el('p:transition', exact, '<p159:morph option="byObject"/>'))
            : el('mc:Choice', { 'xmlns:p14': P14, Requires: 'p14' }, el('p:transition', exact, inner));
        return el('mc:AlternateContent', { 'xmlns:mc': MC }, choice + el('mc:Fallback', {}, el('p:transition', attrs, type === 'move' ? '<p:fade/>' : inner)));
    };

    // A slide's transition as { node, value }, or null.
    const readTransition = (root) => {
        for (const node of kids(root)) {
            const choice = node.name === 'mc:AlternateContent' ? path(node, 'mc:Choice', 'p:transition') || path(node, 'mc:Fallback', 'p:transition') : node.name === 'p:transition' ? node : null;
            if (!choice) continue;
            const a = choice.attrs, how = kids(choice).find((n) => !/:(sndAc|extLst)$/.test(n.name)), name = how ? local(how.name) : '', type = !how ? 'none' : NAMES[name] || name, way = WAYS[type];
            const value = { type }, ms = Object.keys(a).find((k) => /:dur$/.test(k));
            if (way && way[1]) {
                const dir = how.attrs.dir;
                value.direction = (dir && Object.keys(way[1]).find((k) => way[1][k] === dir)) || way[2] || 'left';
            }
            if (ms && Number.isFinite(Number(a[ms]))) value.duration = Number(a[ms]);
            if (a.advTm !== undefined) value.advance = Number(a.advTm);
            if (a.advClick === '0' || a.advClick === 'false') value.click = false;
            return { node, value: tie(value, { type }) };
        }
        return null;
    };

    // ---- builds ----------------------------------------------------------------------------

    // By name: PowerPoint's number for it, its variant in and out, and its usual time.
    const HOW = { appear: [1, 0, 0, 0], fade: [10, 0, 0, 500], wipe: [22, 8, 8, 500], rise: [42, 0, 0, 500], grow: [53, 16, 32, 500], fly: [2, 4, 4, 500] };
    const BY_ID = { ...Object.fromEntries(Object.entries(HOW).map(([k, [id]]) => [id, k])), 23: 'grow', 47: 'rise' };
    const STARTS = { click: 'clickEffect', with: 'withEffect', after: 'afterEffect' };

    const target = (spid, para) => el('p:tgtEl', {}, el('p:spTgt', { spid }, para === undefined ? '' : el('p:txEl', {}, el('p:pRg', { st: String(para), end: String(para) }))));
    const at = (delay) => el('p:stCondLst', {}, el('p:cond', { delay: String(delay) }));
    // Ids are given by `numbered`, when all is together.
    const effect = (b, spid, para, group, start, delay) => {
        const [id, inward, outward] = HOW[b.how], ms = b.how === 'appear' ? 0 : b.ms, to = target(spid, para), tick = b.out ? '' : '#';
        const shown = (when) => el('p:set', {}, el('p:cBhvr', {}, el('p:cTn', { id: '0', dur: '1', fill: 'hold' }, at(when)) + to + '<p:attrNameLst><p:attrName>style.visibility</p:attrName></p:attrNameLst>') + el('p:to', {}, el('p:strVal', { val: b.out ? 'hidden' : 'visible' })));
        const filter = (name) => el('p:animEffect', { transition: b.out ? 'out' : 'in', filter: name }, el('p:cBhvr', {}, el('p:cTn', { id: '0', dur: String(ms) }) + to));
        const value = (v) => typeof v === 'number' ? el('p:fltVal', { val: String(v) }) : el('p:strVal', { val: v });
        const slide = (name, away, additive) => {
            const home = tick + name, [from, end] = b.out ? [home, away] : [away, home];
            return el('p:anim', { calcmode: 'lin', valueType: 'num' }, el('p:cBhvr', { additive }, el('p:cTn', { id: '0', dur: String(ms), fill: 'hold' }) + to + el('p:attrNameLst', {}, el('p:attrName', {}, name)))
                + el('p:tavLst', {}, el('p:tav', { tm: '0' }, el('p:val', {}, value(from))) + el('p:tav', { tm: '100000' }, el('p:val', {}, value(end)))));
        };
        const moves = {
            appear: () => '', fade: () => filter('fade'), wipe: () => filter('wipe(left)'), rise: () => filter('fade') + slide('ppt_x', tick + 'ppt_x') + slide('ppt_y', tick + 'ppt_y+.1'),
            grow: () => slide('ppt_w', 0) + slide('ppt_h', 0) + filter('fade'), fly: () => slide('ppt_x', tick + 'ppt_x', 'base') + slide('ppt_y', '1+' + tick + 'ppt_h/2', 'base'),
        }[b.how]();
        return el('p:par', {}, el('p:cTn', { id: '0', presetID: id, presetClass: b.out ? 'exit' : 'entr', presetSubtype: String(b.out ? outward : inward), fill: 'hold', grpId: group === null ? undefined : String(group), nodeType: STARTS[start] },
            at(delay) + el('p:childTnLst', {}, b.out ? moves + shown(Math.max(0, ms - 1)) : shown(0) + moves)));
    };
    const numbered = (xml) => {
        let id = 0;
        return xml.replace(/(<p:cTn\b[^>]*?\sid=)(?:"[^"]*"|'[^']*')/g, (m, a) => a + '"' + ++id + '"');
    };
    // The first tag of an effect kept from the file, with some attributes new.
    const retagged = (xml, set) => xml.replace(/<p:cTn\b[^>]*>/, (tag) => {
        for (const k in set) {
            tag = tag.replace(new RegExp('\\s' + k + '\\s*=\\s*("[^"]*"|\'[^\']*\')'), '');
            if (set[k] !== undefined) tag = tag.replace('<p:cTn', '<p:cTn ' + k + '="' + set[k] + '"');
        }
        return tag;
    });
    const checked = (b) => {
        if (!b || typeof b !== 'object') throw new TypeError('slides: a build is { item, how, ... }');
        only(b, ['item', 'how', 'by', 'paragraphs', 'start', 'duration', 'delay', 'out'], 'a build');
        const start = b.start === undefined ? 'click' : b.start;
        if (!Object.prototype.hasOwnProperty.call(STARTS, start)) throw new TypeError("slides: a build starts at click, with or after; not '" + start + "'");
        if (b.by !== undefined && b.by !== 'paragraph') throw new TypeError("slides: a build goes by 'paragraph', or all at once; not by '" + b.by + "'");
        return { ...b, start, delay: b.delay === undefined ? 0 : time(b.delay, "a build's delay") };
    };
    const looks = (b) => sig({ ...b, item: undefined, start: undefined });

    const allOf = (node, name, out = []) => {
        for (const c of kids(node)) {
            if (c.name === name) out.push(c);
            allOf(c, name, out);
        }
        return out;
    };
    const targets = (node) => allOf(node, 'p:spTgt').map((n) => n.attrs.spid);
    // Where the paragraphs are that a target names: { edit } with their new numbers when
    // these are others, { gone } when there are none any more, or {}. `moved`: by shape,
    // { count, to }, how many it had and the new number of each that is left.
    const lineOf = (spot, moved) => {
        const m = moved && moved.get(spot.attrs.spid), range = path(spot, 'p:txEl', 'p:pRg'), left = [];
        if (!m || !range) return {};
        const first = Number(range.attrs.st), last = Number(range.attrs.end);
        if (!(first < m.count)) return {};
        for (let i = first; i <= last && i < m.count; i++) if (m.to[i] !== undefined) left.push(m.to[i]);
        if (!left.length) return { gone: true };
        const st = Math.min(...left), end = last < m.count ? Math.max(...left) : last;
        return st === first && end === last ? {} : { edit: { from: range.from, to: range.to, xml: el('p:pRg', { st: String(st), end: String(end) }) } };
    };
    const list = (n) => kids(path(n, 'p:cTn', 'p:childTnLst'));
    const mainOf = (timing) => {
        const all = list(path(timing, 'p:tnLst', 'p:par'));
        return { all, main: all.find((n) => n.name === 'p:seq' && (kid(n, 'p:cTn') || { attrs: {} }).attrs.nodeType === 'mainSeq') || null };
    };

    // The p:timing for `builds`. `about(item)` answers a target as { spid, kind, fill,
    // paragraphs }: 'text', 'chart' or 'other', whether it is filled, and for each
    // paragraph whether it says anything. `old`: { tree, node, moved, gone }, the slide's
    // before, with the paragraphs that moved and whether a shape, by its id, went.
    const timingXml = (builds, about, old) => {
        const steps = [], entries = [], uses = new Map();
        for (const given of builds || []) {
            const b = checked(given), t = about(b.item), from = tied(given), lines = old && old.moved && old.moved.get(t.spid);
            // What has a name here is made anew for paragraphs that are others.
            const others = !!lines && !!(b.by || b.paragraphs) && Object.prototype.hasOwnProperty.call(HOW, b.how) && (t.paragraphs.length !== lines.count || t.paragraphs.some((x, i) => lines.to[i] !== i));
            const same = from && old && from.tree === old.tree && from.spid === t.spid && from.look === looks(given) && !others;
            // Those a file has that the names here do not cover are not made in another.
            if (!same && from && /^(other|emphasis|path)$/.test(b.how)) continue;
            if (!same && !Object.prototype.hasOwnProperty.call(HOW, b.how)) throw new TypeError('slides: a build is ' + Object.keys(HOW).join(', ') + "; not '" + b.how + "'");
            let paras = null;
            if (b.by || b.paragraphs) {
                if (t.kind !== 'text') throw new TypeError('slides: only text is built by its paragraphs');
                const range = b.paragraphs;
                if (range && !(Array.isArray(range) && range.length === 2 && range.every(Number.isInteger) && range[0] >= 0 && range[1] >= range[0] && range[1] < t.paragraphs.length)) throw new RangeError("slides: a build's paragraphs are [first, last], from 0 to " + (t.paragraphs.length - 1));
                paras = t.paragraphs.map((x, i) => x ? i : -1).filter((i) => i >= 0 && (!range || (i >= range[0] && i <= range[1])));
                if (!paras.length) continue;
            }
            let group = null;
            if (t.kind === 'text' || t.kind === 'chart') {
                const key = t.spid + (paras ? ' p' : '');
                // The paragraphs of a text, coming in one after the other, are one build.
                group = paras && b.paragraphs && uses.has(key) && !b.out ? uses.get(key) : null;
                if (group === null) {
                    group = entries.filter((e) => e.spid === t.spid).length;
                    uses.set(key, group);
                    entries.push({ spid: t.spid, xml: t.kind === 'chart' ? el('p:bldGraphic', { spid: t.spid, grpId: String(group) }, '<p:bldAsOne/>')
                        : el('p:bldP', { spid: t.spid, grpId: String(group), build: paras ? 'p' : undefined, animBg: !paras && t.fill ? '1' : undefined }) });
                }
            }
            const ms = b.how === 'appear' ? 0 : b.duration === undefined ? 500 : Math.max(1, time(b.duration, "a build's duration")), one = { ...b, ms };
            const starts = (i) => !i ? b.start : b.paragraphs ? 'with' : b.start === 'after' ? 'after' : 'click';
            if (same) from.nodes.map((n) => ({ n, at: allOf(n, 'p:spTgt').map((x) => lineOf(x, old.moved)) })).filter(({ at }) => !at.some((x) => x.gone)).forEach(({ n, at }, i) => steps.push({
                start: starts(i), length: b.delay + (b.duration || 0), xml: retagged(old.tree.raw(n, at.filter((x) => x.edit).map((x) => x.edit)), { nodeType: STARTS[starts(i)], grpId: group === null ? undefined : group }),
            }));
            else (paras || [undefined]).forEach((p, i) => steps.push({ start: starts(i), length: b.delay + ms, xml: effect(one, t.spid, p, group, starts(i), b.delay) }));
        }
        const before = old && old.node ? mainOf(old.node) : { all: [], main: null }, others = before.all.filter((n) => n !== before.main && !(old.gone && targets(n).some(old.gone)));
        if (!steps.length && !others.length) return '';
        // Clicks have what comes after each other, and that what comes together.
        const clicks = [];
        for (const s of steps) {
            if (s.start === 'click' || !clicks.length) clicks.push({ click: s.start === 'click', groups: [[]] });
            const { groups } = clicks[clicks.length - 1];
            if (s.start === 'after' && groups[groups.length - 1].length) groups.push([]);
            groups[groups.length - 1].push(s);
        }
        const par = (start, inner) => el('p:par', {}, el('p:cTn', { id: '0', fill: 'hold' }, el('p:stCondLst', {}, start) + el('p:childTnLst', {}, inner)));
        const main = clicks.map((c) => {
            let from = 0;
            return par('<p:cond delay="indefinite"/>' + (c.click ? '' : '<p:cond evt="onBegin" delay="0"><p:tn val="2"/></p:cond>'), c.groups.map((g) => {
                const xml = par(el('p:cond', { delay: String(from) }), g.map((s) => s.xml));
                from += Math.max(...g.map((s) => s.length));
                return xml;
            }));
        });
        const turn = (name, event) => el('p:' + name, {}, el('p:cond', { evt: event, delay: '0' }, '<p:tgtEl><p:sldTgt/></p:tgtEl>'));
        const sequence = !main.length ? '' : el('p:seq', { concurrent: '1', nextAc: 'seek' }, el('p:cTn', { id: '0', dur: 'indefinite', nodeType: 'mainSeq' }, el('p:childTnLst', {}, main)) + turn('prevCondLst', 'onPrev') + turn('nextCondLst', 'onNext'));
        const theirs = new Set(others.flatMap(targets)), kept = theirs.size ? kids(kid(old.node, 'p:bldLst')).filter((n) => theirs.has(n.attrs.spid) && !entries.some((e) => String(e.spid) === n.attrs.spid)).map((n) => old.tree.raw(n)) : [];
        const root = el('p:cTn', { id: '0', dur: 'indefinite', restart: 'never', nodeType: 'tmRoot' }, el('p:childTnLst', {}, [sequence, ...others.map((n) => old.tree.raw(n))])), notes = [...entries.map((e) => e.xml), ...kept];
        return el('p:timing', {}, numbered(el('p:tnLst', {}, el('p:par', {}, root))) + (notes.length ? el('p:bldLst', {}, notes) : ''));
    };

    // The builds in a slide's p:timing. `owner(spid)` answers { item, paragraphs }, as
    // `about` does, or null for a shape no item stands for.
    const readBuilds = (tree, timing, owner) => {
        const found = [];
        for (const click of list(mainOf(timing).main)) for (const group of list(click)) for (const node of list(group)) {
            const c = kid(node, 'p:cTn'), a = c ? c.attrs : {}, spot = allOf(node, 'p:spTgt')[0], own = spot && owner(spot.attrs.spid);
            if (!a.presetClass || !own) continue;
            const known = a.presetClass === 'entr' || a.presetClass === 'exit', para = path(spot, 'p:txEl', 'p:pRg'), delay = kid(kid(c, 'p:stCondLst'), 'p:cond'), wait = (n) => Number((kid(kid(n, 'p:stCondLst'), 'p:cond') || { attrs: {} }).attrs.delay) || 0;
            const b = { item: own.item, how: known ? BY_ID[a.presetID] || 'other' : { emph: 'emphasis', path: 'path' }[a.presetClass] || 'other' };
            const ms = Math.max(0, ...allOf(node, 'p:cBhvr').map((x) => kid(x, 'p:cTn')).filter((x) => x && Number(x.attrs.dur) > 1).map((x) => wait(x) + Number(x.attrs.dur)));
            if (a.presetClass === 'exit') b.out = true;
            if (para) b.paragraphs = [Number(para.attrs.st), Number(para.attrs.end)];
            b.start = { withEffect: 'with', afterEffect: 'after' }[a.nodeType] || 'click';
            if (ms) b.duration = ms;
            if (delay && Number(delay.attrs.delay) > 0) b.delay = Number(delay.attrs.delay);
            const last = found[found.length - 1], bare = (x) => sig({ ...x, start: undefined, paragraphs: undefined });
            // Paragraphs next to each other that come together are one build.
            if (last && last.spid === spot.attrs.spid && para && last.b.paragraphs && b.start === 'with' && last.b.paragraphs[1] + 1 === b.paragraphs[0] && bare(last.b) === bare(b)) {
                last.b.paragraphs = [last.b.paragraphs[0], b.paragraphs[1]];
                last.nodes.push(node);
                last.single = false;
            } else found.push({ b, spid: spot.attrs.spid, nodes: [node], own, single: !!para && b.paragraphs[0] === b.paragraphs[1], bare: bare(b) });
        }
        const out = [];
        for (let i = 0; i < found.length; i++) {
            const f = found[i], wanted = f.own.paragraphs ? f.own.paragraphs.map((x, n) => x ? n : -1).filter((n) => n >= 0) : [], run = found.slice(i, i + wanted.length), next = f.b.start === 'after' ? 'after' : 'click';
            // All of a text's, one after the other.
            if (f.single && wanted.length > 1 && run.length === wanted.length && run.every((x, k) => x.single && x.spid === f.spid && x.bare === f.bare && x.b.paragraphs[0] === wanted[k] && (!k || x.b.start === next))) {
                const { paragraphs, ...rest } = f.b;
                f.b = { ...rest, by: 'paragraph' };
                f.nodes = run.flatMap((x) => x.nodes);
                i += wanted.length - 1;
            }
            out.push(tie(f.b, { tree, nodes: f.nodes, spid: f.spid, look: looks(f.b) }));
        }
        return out;
    };

    // The edits that take what is done to shapes and paragraphs that went out of a
    // p:timing, and give the paragraphs that `moved` their new numbers: [], or one of
    // all of it when nothing else is in it.
    const prunedTiming = (timing, isGone, moved) => {
        const spots = allOf(timing, 'p:spTgt').map((n) => ({ n, line: lineOf(n, moved) })), without = new Set(spots.filter((x) => isGone(x.n.attrs.spid) || x.line.gone).map((x) => x.n));
        const lost = (n) => allOf(n, 'p:spTgt').some((x) => without.has(x));
        const edits = [], cut = (n) => edits.push({ from: n.from, to: n.to, xml: '' });
        // Whether a node goes, with the edits inside it when it does not.
        const goes = (n) => {
            const c = kid(n, 'p:cTn'), inner = list(n);
            if (n.name !== 'p:par' && n.name !== 'p:seq') return lost(n);
            if (c && c.attrs.presetClass) return lost(n);
            if (['p:stCondLst', 'p:endCondLst'].some((k) => lost(kid(c, k)))) return true;
            const had = edits.length, left = inner.filter((x) => !goes(x));
            if (inner.length && !left.length) {
                edits.length = had;
                return true;
            }
            for (const x of inner) if (!left.includes(x)) cut(x);
            return false;
        };
        const root = path(timing, 'p:tnLst', 'p:par');
        const shifted = spots.filter((x) => x.line.edit && !without.has(x.n));
        if (!root || (!without.size && !shifted.length)) return [];
        if (without.size && goes(root)) {
            edits.length = 0;
            cut(timing);
            return edits;
        }
        const cuts = edits.slice(), stays = (n) => !cuts.some((e) => n.from >= e.from && n.to <= e.to), left = new Set(spots.filter((x) => stays(x.n)).map((x) => x.n.attrs.spid)), had = new Set(spots.map((x) => x.n.attrs.spid));
        for (const x of shifted) if (stays(x.n)) edits.push(x.line.edit);
        const notes = kid(timing, 'p:bldLst'), old = kids(notes).filter((n) => isGone(n.attrs.spid) || (had.has(n.attrs.spid) && !left.has(n.attrs.spid)));
        if (old.length && old.length === kids(notes).length) cut(notes);
        else old.forEach(cut);
        return edits;
    };

    office.slides.motion = { transitionXml, readTransition, timingXml, readBuilds, prunedTiming };
    Object.assign(globalThis.bro.slides, { transitions: ['none', ...Object.keys(WAYS)], builds: Object.keys(HOW) });
})();
