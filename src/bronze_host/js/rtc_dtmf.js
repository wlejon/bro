// RTCDTMFSender: the tones of a telephone's keys, sent beside the sound as
// telephone-event packets (RFC 4733). js/rtc_media.js has it from `__bro_rtc.objects`.
(function () {
    'use strict';

    const g = globalThis;
    const N = g.__bro_rtc;
    const { state, own, guard, tell } = N.objects;
    const { domError, missing, tag, handler } = g.__bro_media.shared;

    const KEYS = '0123456789*#ABCD';   // by their number in the packets
    const PAUSE = 2000;                // ms, of a comma

    class RTCDTMFToneChangeEvent extends Event {
        constructor(type, init) {
            super(type, init);
            Object.defineProperty(this, 'tone', {
                value: init && init.tone !== undefined ? String(init.tone) : '', enumerable: true,
            });
        }
    }
    tag(RTCDTMFToneChangeEvent, 'RTCDTMFToneChangeEvent');

    // `can()` says whether tones can go out now, `play(key, ms)` sends one.
    class RTCDTMFSender extends EventTarget {
        constructor(key, can, play) {
            guard(key);
            super();
            state.set(this, { object: this, can, play, tones: '', duration: 100, gap: 70, timer: 0 });
        }
        get canInsertDTMF() { return own(this, RTCDTMFSender).can(); }
        get toneBuffer() { return own(this, RTCDTMFSender).tones; }
        insertDTMF(tones, duration, interToneGap) {
            const s = own(this, RTCDTMFSender);
            if (!arguments.length) throw new TypeError('insertDTMF: needs the tones');
            const wanted = String(tones).toUpperCase();
            const time = (v, usual, least) => (missing(v) ? usual : Math.min(Math.max(Number(v) || 0, least), 6000));
            if (!s.can()) throw domError('InvalidStateError', 'insertDTMF: no sound is being sent');
            for (const c of wanted) {
                if (c !== ',' && !KEYS.includes(c)) throw domError('InvalidCharacterError', "insertDTMF: '" + c + "' is no tone");
            }
            s.tones = wanted;
            s.duration = time(duration, 100, 40);
            s.gap = time(interToneGap, 70, 30);
            // One that sounds goes on to its end, and the new ones follow.
            if (wanted && !s.timer) s.timer = g.setTimeout(next, 0, s);
        }
    }
    tag(RTCDTMFSender, 'RTCDTMFSender');
    handler(RTCDTMFSender, 'tonechange');

    function next(s) {
        s.timer = 0;
        if (!s.can()) return;
        const tone = s.tones.slice(0, 1);
        if (tone) {
            s.tones = s.tones.slice(1);
            if (tone !== ',') s.play(KEYS.indexOf(tone), s.duration);
            s.timer = g.setTimeout(next, tone === ',' ? PAUSE : s.duration + s.gap, s);
        }
        tell(s.object, new RTCDTMFToneChangeEvent('tonechange', { tone }));
    }

    Object.assign(N.objects, { RTCDTMFSender });
    Object.assign(g, { RTCDTMFSender, RTCDTMFToneChangeEvent });
})();
