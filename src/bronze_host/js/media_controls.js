// The controls of a <video> or <audio> with `controls` (docs/video-api.js):
// what they show, and what a press on them does. They are drawn, and where each
// part is is known, in layout/media_controls.cpp.
//
// The host says when an element has got or lost the attribute, by the way it
// says things of a <track> (tracksNoted). A press that a listener of the page
// has prevented does nothing here.
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const { report } = M.shared;

    // layout::MediaControls::Part
    const NONE = 0, PLAY = 2, SEEK = 3, MUTE = 4, VOLUME = 5, CAPTIONS = 6, FULLSCREEN = 7, ROW = 8;
    const REST_MS = 3000;        // how long they stay over a video that plays
    const STEP_S = 5;            // what an arrow key goes by

    const states = new WeakMap();   // element -> what its controls are like
    const isMedia = (el) => el instanceof g.HTMLMediaElement;

    // ---- what they show ----------------------------------------------------

    const captionsOf = (el) => Array.from(el.textTracks).filter((t) => t.kind === 'subtitles' || t.kind === 'captions');

    // The first row is for none.
    function rowsOf(s) {
        const tracks = s.sound ? [] : captionsOf(s.element);
        if (!tracks.length) return [];
        const shown = tracks.findIndex((t) => t.mode === 'showing');
        return [{ label: 'Off', on: shown < 0, track: null }].concat(tracks.map((track, i) => (
            { label: track.label || track.language || 'Track ' + (i + 1), on: i === shown, track })));
    }

    const visible = (s) => s.sound || s.open || !!s.drag || s.awake || s.element.paused;

    function show(s) {
        if (!s.on) return;
        s.rows = rowsOf(s);
        if (!s.rows.length) s.open = false;
        M.controlsBegin();
        for (const row of s.rows) M.controlsRow(row.label, row.on);
        M.controlsEnd(s.element, visible(s), s.open, s.over, s.overRow, s.first, s.sound);
    }

    function wake(s) {
        s.awake = true;
        g.clearTimeout(s.timer);
        s.timer = g.setTimeout(() => {
            s.awake = false;
            show(s);
        }, REST_MS);
    }

    // ---- what is pressed ---------------------------------------------------

    function at(s, e) {
        const el = s.element, box = el.getBoundingClientRect(), style = g.getComputedStyle(el);
        const px = (name) => parseFloat(style[name]) || 0;
        const left = el.clientLeft + px('paddingLeft'), top = el.clientTop + px('paddingTop');
        const [part, value] = M.controlsAt(el, e.clientX - box.left - left, e.clientY - box.top - top,
            el.clientWidth - px('paddingLeft') - px('paddingRight'), el.clientHeight - px('paddingTop') - px('paddingBottom'));
        return { part, value };
    }

    function toggle(el) {
        if (el.paused || el.ended) el.play().catch(() => {});   // `error` says why
        else el.pause();
    }

    function slide(s, part, value) {
        const el = s.element;
        if (part === SEEK) {
            if (Number.isFinite(el.duration)) el.currentTime = value * el.duration;
        } else {
            el.volume = value;
            el.muted = value === 0;
        }
        show(s);
    }

    function choose(s, i) {
        const row = s.rows[i];
        s.open = false;
        if (row) {
            for (const t of captionsOf(s.element)) {
                if (t !== row.track && t.mode === 'showing') t.mode = 'disabled';
            }
            if (row.track) row.track.mode = 'showing';
        }
        show(s);
    }

    function fullscreen(el) {
        const done = el.ownerDocument.fullscreenElement === el ? el.ownerDocument.exitFullscreen() : el.requestFullscreen();
        if (done && done.catch) done.catch(() => {});
    }

    function press(s, e) {
        s.slid = false;
        if (e.button !== 0) return;
        const { part, value } = at(s, e);
        if (part !== SEEK && part !== VOLUME) return;
        s.slid = true;
        s.drag = {
            move(m) { slide(s, part, at(s, m).part === part ? at(s, m).value : beside(s, part, m)); },
            up() {
                g.removeEventListener('mousemove', s.drag.move, true);
                g.removeEventListener('mouseup', s.drag.up, true);
                s.drag = null;
                wake(s);
                show(s);
            },
        };
        s.dragY = e.clientY;
        g.addEventListener('mousemove', s.drag.move, true);
        g.addEventListener('mouseup', s.drag.up, true);
        slide(s, part, value);
    }

    // A slider goes on where the pointer has left it: as far along as it is
    // at the height it was pressed at, and to an end beyond that.
    function beside(s, part, m) {
        const level = at(s, { clientX: m.clientX, clientY: s.dragY });
        if (level.part === part) return level.value;
        const box = s.element.getBoundingClientRect();
        for (let x = Math.max(box.left, Math.min(box.right - 1, m.clientX)), step = 4, i = 1; i < 1000; i++) {
            for (const to of [x + i * step, x - i * step]) {
                const near = at(s, { clientX: to, clientY: s.dragY });
                if (near.part === part) return near.value;
            }
        }
        return 0;
    }

    function click(s, e) {
        const slid = s.slid;
        s.slid = false;
        if (slid || !e.isTrusted) return;
        const el = s.element, { part, value } = at(s, e);
        if (part === ROW) return choose(s, value);
        if (part === CAPTIONS) {
            if (value < 1) return choose(s, (s.rows.findIndex((r) => r.on) + 1) % s.rows.length);   // no room for a menu
            s.open = !s.open;
            s.visible = value;
            s.first = 0;
        } else if (s.open && part !== MUTE) {
            s.open = false;
        } else if (part === PLAY || (part === NONE && !s.sound)) {
            toggle(el);
        } else if (part === MUTE) {
            el.muted = !el.muted;
        } else if (part === FULLSCREEN) {
            fullscreen(el);
        }
        show(s);
    }

    function hover(s, e) {
        wake(s);
        const { part, value } = at(s, e);
        s.over = part;
        s.overRow = part === ROW ? value : -1;
        show(s);
    }

    function wheel(s, e) {
        if (!s.open || at(s, e).part !== ROW) return;
        s.first = Math.max(0, Math.min(s.rows.length - s.visible, s.first + Math.sign(e.deltaY)));
        e.preventDefault();
        hover(s, e);
    }

    // For the element that has focus: a press or Tab gives it, as any control.
    function key(s, e) {
        const el = s.element;
        if (e.target !== el || e.ctrlKey || e.altKey || e.metaKey) return;
        const louder = (by) => {
            el.volume = Math.max(0, Math.min(1, el.volume + by));
            if (by > 0) el.muted = false;
        };
        const by = (seconds) => { el.currentTime = Math.max(0, Math.min(el.duration || 0, el.currentTime + seconds)); };
        switch (e.key) {
            case ' ': toggle(el); break;
            case 'ArrowLeft': by(-STEP_S); break;
            case 'ArrowRight': by(STEP_S); break;
            case 'ArrowUp': louder(0.1); break;
            case 'ArrowDown': louder(-0.1); break;
            case 'Escape':
                if (!s.open) return;
                s.open = false;
                break;
            default: return;
        }
        e.preventDefault();
        wake(s);
        show(s);
    }

    // ---- which elements have them ------------------------------------------

    function begin(element) {
        const s = {
            element, on: false, sound: element instanceof g.HTMLAudioElement, awake: false, timer: 0, open: false,
            over: NONE, overRow: -1, first: 0, visible: 0, rows: [], drag: null, dragY: 0, slid: false,
        };
        const on = (target, types, fn, options) => {
            for (const type of types) {
                target.addEventListener(type, (e) => {
                    if (!s.on || e.defaultPrevented) return;
                    try { fn(s, e); } catch (error) { report(error); }
                }, options);
            }
        };
        on(element, ['mousedown'], press);
        on(element, ['click'], click);
        on(element, ['mousemove'], hover);
        on(element, ['keydown'], key);
        on(element, ['wheel'], wheel, { passive: false });
        on(element, ['focus'], () => {
            wake(s);
            show(s);
        });
        on(element, ['mouseleave'], () => {
            s.over = NONE;
            s.overRow = -1;
            s.awake = false;
            show(s);
        });
        on(element, ['play', 'pause', 'ended', 'timeupdate', 'seeked', 'volumechange', 'durationchange', 'loadedmetadata',
            'emptied'], show);
        on(element.textTracks, ['change', 'addtrack', 'removetrack'], show);
        return s;
    }

    function noted(element) {
        const on = element.hasAttribute('controls');
        let s = states.get(element);
        if (!s) {
            if (!on) return;
            s = begin(element);
            states.set(element, s);
        }
        if (s.on === on) {
            show(s);   // what it draws with may be new
            return;
        }
        s.on = on;
        if (on) {
            show(s);
            return;
        }
        s.open = false;
        g.clearTimeout(s.timer);
        M.controlsNone(element);
    }

    const { tracksNoted } = M;
    M.tracksNoted = (element) => {
        tracksNoted(element);
        if (isMedia(element)) noted(element);
    };
})();
