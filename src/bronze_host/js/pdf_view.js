// bro.pdf.view (docs/pdf-read-api.js): a PDF's pages one under another in an
// element, drawn as they scroll into sight, with links, text that is selected
// by dragging and copied, and a search that goes on in the background. An app
// can put its own things over a page (onShow, pageElement, place).
// host_pdf_read.cpp calls it, and so does the page made for a PDF in an
// <iframe>, <embed> or <object> (sub_document.cpp).

(function () {
    const g = globalThis;
    const GAP = 12;
    const KEPT = 8;          // pages drawn beyond those in sight
    const WHOLE = 4e6;       // pixels of a page drawn as one
    const COARSE = 1e6;      // and of what lies under the tiles of a larger one
    const TILE = 1024;       // pixels either way
    const SLICE = 10;        // ms of drawing or searching at a time

    const clamp = (v, low, high) => Math.min(high, Math.max(low, v));

    g.__bro_pdf_view = function (host, source, options) {
        const opts = options || {};
        const document = host.ownerDocument || g.document;
        const own = typeof source === 'string' || !source || typeof source.page !== 'function';
        const doc = own ? bro.pdf.open(source, { password: opts.password }) : source;

        const make = (parent, style) => {
            const e = document.createElement('div');
            for (const k in style) e.style[k] = style[k];
            parent.appendChild(e);
            return e;
        };
        const scroller = make(host, {
            position: 'relative', width: '100%', height: '100%', overflow: 'auto',
            background: opts.background || '#525659', userSelect: 'none', cursor: 'default',
        });
        const sheet = make(scroller, { position: 'relative' });

        // A page as it is shown. Its `box` (its element) is made when it is first
        // needed, and in that `paper`, which holds `canvas`, drawn at `scale`
        // pixels to a point, and `tiles` over it. `shown` is the scale onShow was
        // last told of.
        const entries = () => doc.pageSizes.map((s, i) => ({
            number: i + 1, width: s.width, height: s.height, page: null, box: null, paper: null, canvas: null, tiles: new Map(), marks: null, words: null, links: null,
            scale: 0, shown: 0, top: 0, left: 0, w: 0, h: 0, used: 0,
        }));
        const pageOf = (p) => p.page || (p.page = doc.page(p.number));
        let pages = entries();
        let scale = 1, fitted = !(opts.scale > 0), turn = 0, closed = false, selectable = true;
        let from = null, to = null, dragging = false;     // carets: {page, word, char}
        let timer = 0, calm = 0;                          // of the drawing still to be done, which waits until `calm` while the scale changes
        let found = [], sought = null, hunt = null;       // sought: what search was last asked, [text, options]; hunt: how far it is

        // ---- Laying out ------------------------------------------------------

        function boxOf(p) {
            if (p.box) return p.box;
            p.box = make(sheet, { position: 'absolute', background: '#fff', overflow: 'hidden' });
            p.paper = make(p.box, { position: 'absolute', left: '0', top: '0', width: '100%', height: '100%', overflow: 'hidden' });
            fitBox(p);
            return p.box;
        }

        const fit = (e, x, y, w, h) => {
            e.style.left = x + 'px';
            e.style.top = y + 'px';
            e.style.width = w + 'px';
            e.style.height = h + 'px';
        };
        const fitTile = (t) => fit(t.canvas, t.x * scale, t.y * scale, t.w * scale, t.h * scale);

        function fitBox(p) {
            fit(p.box, p.left, p.top, p.w, p.h);
            if (p.canvas) fit(p.canvas, 0, 0, p.w, p.h);
            for (const t of p.tiles.values()) fitTile(t);
        }

        function layOut() {
            const wide = scroller.clientWidth || 800;
            let widest = 1;
            for (const p of pages) widest = Math.max(widest, p.width);
            if (fitted) scale = clamp((wide - 2 * GAP) / widest, 0.1, 8);
            const across = Math.max(wide, widest * scale + 2 * GAP);
            let y = GAP;
            for (const p of pages) {
                p.w = Math.round(p.width * scale);
                p.h = Math.round(p.height * scale);
                p.top = y;
                p.left = Math.round((across - p.w) / 2);
                y += p.h + GAP;
                if (p.box) fitBox(p);
            }
            sheet.style.width = across > wide ? across + 'px' : '100%';
            sheet.style.height = y + 'px';
        }

        // ---- Drawing -----------------------------------------------------------
        //
        // A page is one canvas up to WHOLE pixels. A larger one is a coarse canvas
        // with tiles over it where it is in sight. What was drawn at another scale
        // stays, stretched, until what replaces it is there.

        function dropTile(p, key) {
            p.tiles.get(key).canvas.remove();
            p.tiles.delete(key);
        }

        function drop(p) {
            if (p.canvas) p.canvas.remove();
            p.canvas = null;
            p.scale = 0;
            p.words = p.links = null;
            for (const key of [...p.tiles.keys()]) dropTile(p, key);
        }

        // Pixels to a point: of the canvas, and of the tiles (0 for none).
        function wanted(p) {
            const sharp = scale * (g.devicePixelRatio || 1), area = p.width * p.height;
            if (area * sharp * sharp <= WHOLE) return { canvas: sharp, tiles: 0 };
            return { canvas: Math.sqrt(COARSE / area), tiles: sharp };
        }

        function newCanvas() {
            const canvas = document.createElement('canvas');
            canvas.style.position = 'absolute';
            return canvas;
        }

        function drawCanvas(p, pixels) {
            const canvas = newCanvas(), old = p.canvas;
            boxOf(p);
            fit(canvas, 0, 0, p.w, p.h);
            pageOf(p).render(canvas, { scale: pixels });
            p.paper.insertBefore(canvas, p.paper.firstChild);
            p.canvas = canvas;
            p.scale = pixels;
            if (old) old.remove();
        }

        function drawTile(p, key, pixels, x, y) {
            const t = { canvas: newCanvas(), pixels, x, y, w: Math.min(TILE / pixels, p.width - x), h: Math.min(TILE / pixels, p.height - y) };
            fitTile(t);
            pageOf(p).render(t.canvas, { scale: pixels, region: { x, y, width: t.w, height: t.h } });
            p.paper.appendChild(t.canvas);
            p.tiles.set(key, t);
        }

        // The part of a page that is in sight, and `more` CSS pixels around it, in points.
        function part(p, more) {
            const x = scroller.scrollLeft - p.left, y = scroller.scrollTop - p.top;
            return { x0: (x - more) / scale, y0: (y - more) / scale, x1: (x + (scroller.clientWidth || 800) + more) / scale, y1: (y + (scroller.clientHeight || 600) + more) / scale };
        }

        // The tile to draw next, the nearest to the middle of what is in sight.
        function nextTile(p, pixels) {
            const size = TILE / pixels, s = part(p, 60), midX = (s.x0 + s.x1) / 2, midY = (s.y0 + s.y1) / 2;
            const last = (length, end) => Math.min(Math.ceil(length / size - 1e-6), Math.ceil(end / size)) - 1;
            let best = null, least = Infinity;
            for (let j = Math.max(0, Math.floor(s.y0 / size)); j <= last(p.height, s.y1); j++)
                for (let i = Math.max(0, Math.floor(s.x0 / size)); i <= last(p.width, s.x1); i++) {
                    const key = pixels + ' ' + i + ' ' + j, d = Math.hypot((i + 0.5) * size - midX, (j + 0.5) * size - midY);
                    if (d < least && !p.tiles.has(key)) {
                        least = d;
                        best = () => drawTile(p, key, pixels, i * size, j * size);
                    }
                }
            return best;
        }

        // What there is to draw next, or null. Pages with nothing on them come first.
        function next() {
            const sight = inSight(), bare = sight.find((p) => !p.canvas);
            if (bare) return () => drawCanvas(bare, wanted(bare).canvas);
            for (const p of sight) {
                const want = wanted(p);
                if (want.tiles ? p.scale < want.canvas : p.scale !== want.canvas) return () => drawCanvas(p, want.canvas);
                const tile = want.tiles ? nextTile(p, want.tiles) : null;
                if (tile) return tile;
                for (const [key, t] of [...p.tiles]) if (t.pixels !== want.tiles) dropTile(p, key);
            }
            return null;
        }

        // Draws a few milliseconds at a time, so that scrolling goes on meanwhile.
        function drawSome() {
            timer = 0;
            if (closed) return;
            const until = g.performance.now() + SLICE;
            for (let job = next(); job; job = next()) {
                job();
                if (g.performance.now() > until) {
                    drawLater();
                    return;
                }
            }
        }
        function drawLater() {
            g.clearTimeout(timer);
            timer = g.setTimeout(drawSome, Math.max(0, calm - g.performance.now()));
        }

        function inSight() {
            const top = scroller.scrollTop, bottom = top + (scroller.clientHeight || 600);
            return pages.filter((p) => p.top < bottom + 100 && p.top + p.h > top - 100);
        }

        function refresh() {
            if (closed) return;
            turn++;
            const until = g.performance.now() + 3 * SLICE;
            for (const p of inSight()) {
                p.used = turn;
                boxOf(p);
                if (!p.canvas && g.performance.now() < until) drawCanvas(p, wanted(p).canvas);
                mark(p);
                if (opts.onShow && p.shown !== scale) {
                    p.shown = scale;
                    opts.onShow(p.number, p.box, scale);
                }
            }
            for (const p of pages) {
                if (!p.tiles.size) continue;
                const s = part(p, scroller.clientHeight || 600);
                for (const [key, t] of [...p.tiles]) if (t.x > s.x1 || t.y > s.y1 || t.x + t.w < s.x0 || t.y + t.h < s.y0) dropTile(p, key);
            }
            const idle = pages.filter((p) => (p.canvas || p.words) && p.used !== turn).sort((a, b) => b.used - a.used);
            for (const p of idle.slice(KEPT)) drop(p);
            if (next()) drawLater();
        }

        // ---- Text ----------------------------------------------------------

        // The page's words in reading order.
        function wordsOf(p) {
            if (p.words) return p.words;
            const words = pageOf(p).words({ characters: true });
            p.words = [];
            for (const line of pageOf(p).lines()) {
                line.words.forEach((w, i) => p.words.push({ ...words[w], chars: Array.from(words[w].text), last: i === line.words.length - 1, paragraph: line.paragraph }));
            }
            return p.words;
        }

        // The caret nearest a point of the page (in points).
        function caretAt(index, x, y) {
            const words = wordsOf(pages[index]);
            let best = -1, least = Infinity;
            words.forEach((w, i) => {
                const dx = Math.max(w.x - x, 0, x - w.x - w.width), dy = Math.max(w.y - y, 0, y - w.y - w.height);
                const d = dx + dy * 4;
                if (d < least) { least = d; best = i; }
            });
            if (best < 0) return { page: index, word: 0, char: 0 };
            const w = words[best];
            const upright = Math.abs(w.angle) === 90;
            let t = upright ? (y - w.y) / w.height : (x - w.x) / w.width;
            if (w.angle === -90 || w.angle === 180) t = 1 - t;
            if (w.rightToLeft) t = 1 - t;
            let char = 0;
            while (char < w.ends.length && t > ((char ? w.ends[char - 1] : 0) + w.ends[char]) / 2) char++;
            return { page: index, word: best, char };
        }

        const before = (a, b) => a.page - b.page || a.word - b.word || a.char - b.char;

        function ordered() {
            if (!from || !to || before(from, to) === 0) return null;
            return before(from, to) < 0 ? [from, to] : [to, from];
        }

        // The words of page `index` that are selected, each with its part.
        function* selected(index) {
            const span = ordered();
            if (!span || index < span[0].page || index > span[1].page) return;
            const words = wordsOf(pages[index]);
            const first = index === span[0].page ? span[0].word : 0;
            const last = index === span[1].page ? span[1].word : words.length - 1;
            for (let i = first; i <= last && i < words.length; i++) {
                const a = index === span[0].page && i === first ? span[0].char : 0;
                const b = index === span[1].page && i === last ? span[1].char : words[i].chars.length;
                if (b > a) yield { word: words[i], a, b };
            }
        }

        function selectionText() {
            const span = ordered();
            if (!span) return '';
            let out = '';
            for (let i = span[0].page; i <= span[1].page; i++) {
                let previous = null;
                for (const s of selected(i)) {
                    if (previous) out += previous.last ? (previous.paragraph === s.word.paragraph ? '\n' : '\n\n') : ' ';
                    else if (out) out += '\n\n';
                    out += s.word.chars.slice(s.a, s.b).join('');
                    previous = s.word;
                }
            }
            return out;
        }

        // Where the text selected on page `index` is, a box to a line.
        function selectedBoxes(index) {
            const boxes = [];
            for (const s of selected(index)) {
                const w = s.word;
                let a = s.a ? w.ends[s.a - 1] : 0, b = s.b <= w.ends.length ? w.ends[s.b - 1] : 1;
                if (w.rightToLeft) [a, b] = [1 - b, 1 - a];
                if (w.angle === -90 || w.angle === 180) [a, b] = [1 - b, 1 - a];
                const box = Math.abs(w.angle) === 90
                    ? { x: w.x, y: w.y + a * w.height, width: w.width, height: (b - a) * w.height }
                    : { x: w.x + a * w.width, y: w.y, width: (b - a) * w.width, height: w.height };
                const last = boxes[boxes.length - 1];
                // Words of one line are marked as one; a row of a table may have several under one another.
                const beside = last && Math.min(last.y + last.height, box.y + box.height) - Math.max(last.y, box.y) > Math.min(last.height, box.height) / 2;
                if (beside && last.line === w.line && Math.abs(w.angle) !== 90) {
                    const right = Math.max(last.x + last.width, box.x + box.width), bottom = Math.max(last.y + last.height, box.y + box.height);
                    last.x = Math.min(last.x, box.x);
                    last.y = Math.min(last.y, box.y);
                    last.width = right - last.x;
                    last.height = bottom - last.y;
                } else {
                    boxes.push({ ...box, line: w.line });
                }
            }
            return boxes;
        }

        // What is selected and found, over the page and under what an app puts there.
        function mark(p) {
            const index = p.number - 1;
            if (p.marks) p.marks.remove();
            p.marks = null;
            const boxes = selectedBoxes(index).map((b) => ({ ...b, color: 'rgba(40, 110, 230, 0.35)' }));
            for (const m of found) if (m.page === index + 1) for (const b of m.boxes) boxes.push({ ...b, color: 'rgba(255, 190, 0, 0.45)' });
            if (!boxes.length) return;
            p.marks = make(boxOf(p), { position: 'absolute', left: '0', top: '0', width: '100%', height: '100%', pointerEvents: 'none' });
            if (p.paper.nextSibling !== p.marks) p.box.insertBefore(p.marks, p.paper.nextSibling);
            for (const b of boxes)
                make(p.marks, {
                    position: 'absolute', background: b.color, left: b.x * scale + 'px', top: b.y * scale + 'px',
                    width: b.width * scale + 'px', height: b.height * scale + 'px',
                });
        }

        function markAll() { for (const p of inSight()) mark(p); }

        // ---- Searching -------------------------------------------------------

        // `found` grows page by page from the page that is shown on, at first
        // while it is waited for and then in the background, always in the order
        // of the pages. The first place is gone to, unless the reader has moved on.
        function seek(go) {
            hunt = null;
            found = [];
            if (!sought) return;
            const o = sought[1] || {}, here = view.page;
            const all = Array.isArray(o.pages) ? o.pages.slice().sort((a, b) => a - b) : pages.map((p) => p.number);
            hunt = { pages: [...all.filter((n) => n >= here), ...all.filter((n) => n < here)], at: 0, max: o.max === undefined ? 10000 : o.max, here, go, scrolled: scroller.scrollTop };
            seekSome(hunt, 3 * SLICE);
        }

        function seekSome(h, time) {
            if (closed || h !== hunt) return;
            const until = g.performance.now() + time, had = found.length;
            while (h.at < h.pages.length && found.length < h.max) {
                const n = h.pages[h.at++], hits = doc.search(sought[0], { ...sought[1], pages: [n], max: h.max - found.length });
                if (hits.length) {
                    const at = found.findIndex((m) => m.page > n);
                    found.splice(at < 0 ? found.length : at, 0, ...hits);
                }
                if (g.performance.now() > until) break;
            }
            const done = h.at >= h.pages.length || found.length >= h.max;
            if (done) hunt = null;
            else g.scheduler.postTask(() => seekSome(h, SLICE), { priority: 'background' });
            if (found.length > had) {
                const first = found.find((m) => m.page >= h.here) || found[0];
                if (h.go && !had && scroller.scrollTop === h.scrolled) view.goTo(first.page, first.boxes.length ? first.boxes[0].y - 40 : 0);
                else markAll();
            }
            if (opts.onFind) opts.onFind(found, done);
        }

        // ---- The pointer and the keyboard -----------------------------------

        // The page under the event, or the nearest, and where on it.
        function place(e) {
            const r = scroller.getBoundingClientRect();
            const x = e.clientX - r.left + scroller.scrollLeft, y = e.clientY - r.top + scroller.scrollTop;
            let index = pages.findIndex((p) => y < p.top + p.h + GAP / 2);
            if (index < 0) index = pages.length - 1;
            const p = pages[index];
            return p ? { index, x: (x - p.left) / scale, y: (y - p.top) / scale } : null;
        }

        function linkAt(at) {
            if (!at) return null;
            const p = pages[at.index];
            if (!p.links) p.links = pageOf(p).links();
            return p.links.find((l) => at.x >= l.x && at.x < l.x + l.width && at.y >= l.y && at.y < l.y + l.height) || null;
        }

        let pressed = null;
        const onDown = (e) => {
            if (e.button !== 0 || !selectable) return;
            const at = place(e);
            if (!at) return;
            pressed = linkAt(at);
            dragging = true;
            from = to = caretAt(at.index, at.x, at.y);
            markAll();
        };
        const onMove = (e) => {
            const at = selectable ? place(e) : null;
            if (!at) return;
            if (!dragging) {
                scroller.style.cursor = linkAt(at) ? 'pointer' : 'default';
                return;
            }
            if (!(e.buttons & 1)) { dragging = false; return; }
            to = caretAt(at.index, at.x, at.y);
            markAll();
        };
        const onUp = (e) => {
            if (!dragging) return;
            dragging = false;
            const link = linkAt(place(e));
            if (!link || link !== pressed || ordered()) return;
            if (link.page) view.goTo(link.page, link.toY);
            else if (link.url && opts.onLink) opts.onLink(link.url);
        };
        const onKey = (e) => {
            if (!(e.ctrlKey || e.metaKey) || String(e.key).toLowerCase() !== 'c') return;
            const text = selectionText();
            if (text && g.navigator && g.navigator.clipboard) g.navigator.clipboard.writeText(text);
        };
        const onResize = () => { if (fitted) view.fit(); else refresh(); };
        scroller.addEventListener('mousedown', onDown);
        scroller.addEventListener('mousemove', onMove);
        scroller.addEventListener('mouseup', onUp);
        scroller.addEventListener('scroll', () => refresh());
        g.addEventListener('resize', onResize);
        // Keys go to the app's own page, also while a frame in it is used.
        const keyed = [document];
        try { if (g.parent && g.parent !== g && g.parent.document) keyed.push(g.parent.document); } catch { /* another app's */ }
        for (const d of keyed) d.addEventListener('keydown', onKey);

        const view = {
            document: doc,
            element: scroller,
            get scale() { return scale; },
            set scale(v) {
                if (!(v > 0)) throw new RangeError('scale is a number above 0');
                fitted = false;
                rescale(clamp(v, 0.05, 16));
            },
            /** The page at the top of what is shown. */
            get page() {
                const y = scroller.scrollTop + (scroller.clientHeight || 0) / 3;
                const i = pages.findIndex((p) => y < p.top + p.h + GAP);
                return i < 0 ? pages.length : i + 1;
            },
            get selection() { return selectionText(); },
            /** Where that is: [{page, boxes}]. */
            get selectionBoxes() {
                const span = ordered(), out = [];
                for (let i = span ? span[0].page : 0; span && i <= span[1].page; i++) {
                    const boxes = selectedBoxes(i).map((b) => ({ x: b.x, y: b.y, width: b.width, height: b.height }));
                    if (boxes.length) out.push({ page: i + 1, boxes });
                }
                return out;
            },
            /** Whether the pointer selects text and follows links. */
            get selectable() { return selectable; },
            set selectable(v) {
                selectable = !!v;
                dragging = false;
                scroller.style.cursor = selectable ? 'default' : 'inherit';
            },
            get found() { return found; },
            /** Whether there are pages that `search` has not come to yet. */
            get searching() { return !!hunt; },
            /** The page under a pointer event (or the nearest) and where on it, in points. */
            place(e) {
                const at = place(e);
                return at && { page: at.index + 1, x: at.x, y: at.y };
            },
            pageElement(number) {
                const p = pages[number - 1];
                return p ? boxOf(p) : null;
            },
            /** The document was changed: shows it as it is now, at the same place. */
            update() {
                const old = pages, top = scroller.scrollTop;
                pages = entries();
                old.forEach((p, i) => {
                    if (p.marks) p.marks.remove();
                    const now = pages[i];
                    if (now) {
                        now.box = p.box;
                        now.paper = p.paper;
                    } else if (p.box) p.box.remove();
                    drop(p);
                });
                from = to = null;
                dragging = false;
                found = [];
                layOut();
                scroller.scrollTop = top;
                refresh();
                seek(false);
            },
            goTo(number, y) {
                const p = pages[clamp(Math.trunc(number) || 1, 1, pages.length) - 1];
                if (!p) return;
                scroller.scrollTop = Math.max(0, p.top + (y > 0 ? y * scale : 0) - GAP);
                refresh();
            },
            fit() {
                fitted = true;
                rescale(0);
            },
            select(first, last) {
                from = first ? { page: first.page - 1, word: first.word, char: first.char || 0 } : null;
                to = last ? { page: last.page - 1, word: last.word, char: last.char || 0 } : null;
                markAll();
            },
            search(text, options) {
                sought = text ? [text, options] : null;
                seek(true);
                if (!found.length) markAll();
                return found;
            },
            close() {
                if (closed) return;
                closed = true;
                g.clearTimeout(timer);
                hunt = null;
                g.removeEventListener('resize', onResize);
                for (const d of keyed) d.removeEventListener('keydown', onKey);
                scroller.remove();
                if (own) doc.close();
            },
        };

        // Another scale, with the same place at the top.
        function rescale(to) {
            const at = view.page - 1, p = pages[at];
            const down = p && p.h ? (scroller.scrollTop - p.top) / p.h : 0;
            if (to) scale = to;
            layOut();
            if (p) scroller.scrollTop = Math.max(0, p.top + down * p.h);
            calm = g.performance.now() + 80;
            refresh();
        }

        if (opts.scale > 0) scale = opts.scale;
        layOut();
        if (opts.page > 1) view.goTo(opts.page);
        else refresh();
        return view;
    };
})();
