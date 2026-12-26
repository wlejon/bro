// bro.eye.why for an element of the page (docs/eye-api.js; a scene's node is
// src/eye/eye_why.cpp). host_eye_why.cpp calls it with the element and
// `picture`, which draws the page and gives its pixels as an ImageData.

(function () {
    const g = globalThis;
    const NOTICED = 3;   // eye_why.cpp's kNoticed and kPixelChange
    const CHANGE = 1.2;

    function nameOf(el) {
        let s = el.tagName.toLowerCase();
        if (el.id) s += '#' + el.id;
        else if (el.classList.length) s += '.' + el.classList[0];
        return s;
    }

    function parentOf(el) {
        if (el.parentElement) return el.parentElement;
        const root = el.getRootNode ? el.getRootNode() : null;
        return root && root.host ? root.host : null;
    }

    const linear = new Float64Array(256);
    for (let i = 0; i < 256; i++) {
        const c = i / 255;
        linear[i] = c <= 0.04045 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4);
    }

    function oklab(d, i, out) {
        const r = linear[d[i]], gr = linear[d[i + 1]], b = linear[d[i + 2]];
        const l = Math.cbrt(0.4122214708 * r + 0.5363325363 * gr + 0.0514459929 * b);
        const m = Math.cbrt(0.2119034982 * r + 0.6806995451 * gr + 0.1073969566 * b);
        const s = Math.cbrt(0.0883024619 * r + 0.2817188376 * gr + 0.6299787005 * b);
        out[0] = 0.2104542553 * l + 0.793617785 * m - 0.0040720468 * s;
        out[1] = 1.9779984951 * l - 2.428592205 * m + 0.4505937099 * s;
        out[2] = 0.0259040371 * l + 0.7827717662 * m - 0.808675766 * s;
    }

    // What of `a` differs from `b` in the rectangle (picture pixels).
    function changeBetween(a, b, x0, y0, x1, y1) {
        const c = { pixels: 0, contrast: 0, x0: a.width, y0: a.height, x1: 0, y1: 0 };
        if (a.width !== b.width || a.height !== b.height) return c;
        const p = a.data, q = b.data, u = [0, 0, 0], v = [0, 0, 0];
        for (let y = Math.max(0, y0); y < Math.min(a.height, y1); y++) {
            for (let x = Math.max(0, x0); x < Math.min(a.width, x1); x++) {
                const i = (y * a.width + x) * 4;
                if (p[i] === q[i] && p[i + 1] === q[i + 1] && p[i + 2] === q[i + 2]) continue;
                oklab(p, i, u);
                oklab(q, i, v);
                const d = 100 * Math.hypot(u[0] - v[0], u[1] - v[1], u[2] - v[2]);
                if (d < CHANGE) continue;
                c.pixels++;
                c.contrast += d;
                if (x < c.x0) c.x0 = x;
                if (y < c.y0) c.y0 = y;
                if (x >= c.x1) c.x1 = x + 1;
                if (y >= c.y1) c.y1 = y + 1;
            }
        }
        if (c.pixels) c.contrast /= c.pixels;
        return c;
    }

    const px = (v) => String(Math.round(v * 10) / 10);

    // The union of the boxes of `el` and what is in it.
    function extentOf(el) {
        const r = el.getBoundingClientRect();
        let box = { left: r.left, top: r.top, right: r.right, bottom: r.bottom };
        let any = r.width > 0 && r.height > 0;
        for (const child of el.querySelectorAll('*')) {
            const c = child.getBoundingClientRect();
            if (!(c.width > 0 && c.height > 0)) continue;
            box = any ? {
                left: Math.min(box.left, c.left), top: Math.min(box.top, c.top),
                right: Math.max(box.right, c.right), bottom: Math.max(box.bottom, c.bottom),
            } : { left: c.left, top: c.top, right: c.right, bottom: c.bottom };
            any = true;
        }
        return any ? box : null;
    }

    g.__bro_eye_why = function (el, picture) {
        const out = { seen: false, pixels: 0, contrast: 0, box: [0, 0, 0, 0], width: g.innerWidth, height: g.innerHeight, reasons: [] };
        const because = (kind, message, about) => {
            out.reasons.push({ kind, message, node: about && about !== el ? nameOf(about) : '' });
        };
        if (!el.isConnected) {
            because('detached', 'it is not in the document');
            return out;
        }

        for (let e = el; e; e = parentOf(e)) {
            const style = g.getComputedStyle(e);
            const whose = e === el ? 'its' : nameOf(e) + "'s";
            if (style.display === 'none') because('hidden', whose + ' display is none', e);
            if (parseFloat(style.opacity) === 0) because('transparent', whose + ' opacity is 0', e);
            const up = e.parentElement;
            if (up && up.tagName === 'DETAILS' && !up.open && e !== up.querySelector(':scope > summary')) because('hidden', nameOf(up) + ' is closed', up);
        }
        const own = g.getComputedStyle(el);
        if (own.visibility !== 'visible') {
            let from = el;
            for (let e = parentOf(el); e && g.getComputedStyle(e).visibility === own.visibility; e = parentOf(e)) from = e;
            because('hidden', (from === el ? 'its' : nameOf(from) + "'s") + ' visibility is ' + own.visibility, from);
        }
        if (out.reasons.length) return out;

        const box = extentOf(el);
        if (!box) {
            const r = el.getBoundingClientRect();
            because('no-size', 'its box is ' + px(r.width) + ' by ' + px(r.height) + ' and nothing in it is larger' +
                (el.childNodes.length ? '' : ': it is empty'));
            return out;
        }
        const w = out.width, h = out.height;
        const sides = [['left', -box.right], ['right', box.left - w], ['top', -box.bottom], ['bottom', box.top - h]];
        for (const [side, by] of sides) {
            if (by < 0) continue;
            const vertical = side === 'top' || side === 'bottom';
            because('off-screen', 'it is ' + px(by) + ' px past the ' + side + ' of the ' + (vertical ? h : w) + ' px window' +
                (own.position === 'fixed' ? '' : ': scrollIntoView() brings it in if the page scrolls that far'));
        }
        let clip = { left: 0, top: 0, right: w, bottom: h };
        for (let e = parentOf(el), out_ = own.position === 'fixed'; e && !out_ && e !== g.document.documentElement; e = parentOf(e)) {
            const s = g.getComputedStyle(e);
            if (e === g.document.body || (s.overflowX === 'visible' && s.overflowY === 'visible')) continue;
            const r = e.getBoundingClientRect();
            clip = {
                left: Math.max(clip.left, r.left), top: Math.max(clip.top, r.top),
                right: Math.min(clip.right, r.right), bottom: Math.min(clip.bottom, r.bottom),
            };
            if (box.right <= r.left || box.left >= r.right || box.bottom <= r.top || box.top >= r.bottom) {
                const scrolls = /auto|scroll/.test(s.overflowX + s.overflowY);
                because('clipped', 'it is outside ' + nameOf(e) + ', which ' +
                    (scrolls ? 'scrolls: scrollIntoView() brings it in' : 'shows nothing past its edges (overflow ' + s.overflowY + ')'), e);
            }
        }
        if (out.reasons.length) return out;

        const withIt = picture();
        const styled = el.getAttribute('style');
        el.style.setProperty('transition', 'none', 'important');
        el.style.setProperty('animation', 'none', 'important');
        el.style.setProperty('opacity', '0', 'important');
        let without;
        try {
            without = picture();
        } finally {
            if (styled === null) el.removeAttribute('style');
            else el.setAttribute('style', styled);
        }
        const scale = withIt.width / w;
        const change = changeBetween(withIt, without, Math.floor((box.left - 2) * scale), Math.floor((box.top - 2) * scale),
            Math.ceil((box.right + 2) * scale), Math.ceil((box.bottom + 2) * scale));
        out.pixels = change.pixels;
        out.contrast = change.contrast;
        if (change.pixels) {
            out.box = [change.x0 / scale, change.y0 / scale, (change.x1 - change.x0) / scale, (change.y1 - change.y0) / scale];
        }
        out.seen = change.pixels >= 4 && change.contrast >= NOTICED;
        if (out.seen) return out;

        const over = new Map();
        let points = 0;
        const x0 = Math.max(box.left, clip.left), x1 = Math.min(box.right, clip.right);
        const y0 = Math.max(box.top, clip.top), y1 = Math.min(box.bottom, clip.bottom);
        for (let i = 0; i < 49; i++) {
            const hit = g.document.elementFromPoint(x0 + (x1 - x0) * ((i % 7) + 0.5) / 7, y0 + (y1 - y0) * (Math.floor(i / 7) + 0.5) / 7);
            if (!hit) continue;
            points++;
            if (hit !== el && !el.contains(hit) && !hit.contains(el)) over.set(hit, (over.get(hit) || 0) + 1);
        }
        const by = [...over].sort((a, b) => b[1] - a[1]);
        if (change.pixels >= 4) {
            because('blends-in', 'it changes ' + change.pixels + ' pixels, by ' + change.contrast.toFixed(1) +
                ' (2 is just noticeable): its color ' + own.color + ' and background ' + own.backgroundColor + ' are near to what is behind');
        } else if (by.length) {
            const covered = by.reduce((n, [, c]) => n + c, 0);
            because('covered', nameOf(by[0][0]) + ' is in front of it' + (by.length > 1 ? ', with ' + by.slice(1, 3).map(([e]) => nameOf(e)).join(' and ') : '') +
                ' (at ' + covered + ' of ' + points + ' points of it)', by[0][0]);
        } else {
            const text = (el.textContent || '').trim();
            because('draws-nothing', 'its box is ' + px(box.right - box.left) + ' by ' + px(box.bottom - box.top) +
                ' and it changes no pixel: ' + (text ? 'its text is ' + own.color + ' on the same, or something that takes no pointer events is in front'
                    : 'it has no text, no border, and a background of ' + own.backgroundColor));
        }
        return out;
    };
})();
