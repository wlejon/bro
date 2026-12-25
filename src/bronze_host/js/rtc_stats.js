// RTCStatsReport, out of the rows a connection's transports answer with.
// js/rtc_connection.js has it from `__bro_rtc.objects`.
(function () {
    'use strict';

    const g = globalThis;
    const N = g.__bro_rtc;
    const { state, own, guard, inside, inTask, entry, sourceRow } = N.objects;
    const { tag } = g.__bro_media.shared;

    class RTCStatsReport {
        constructor(key, rows) {
            guard(key);
            state.set(this, new Map(rows.map((row) => [row.id, row])));
        }
        get size() { return own(this, RTCStatsReport).size; }
        get(id) { return own(this, RTCStatsReport).get(String(id)); }
        has(id) { return own(this, RTCStatsReport).has(String(id)); }
        keys() { return own(this, RTCStatsReport).keys(); }
        values() { return own(this, RTCStatsReport).values(); }
        entries() { return own(this, RTCStatsReport).entries(); }
        [Symbol.iterator]() { return this.entries(); }
        forEach(fn, self) {
            for (const [id, row] of own(this, RTCStatsReport)) fn.call(self, row, id, this);
        }
    }
    tag(RTCStatsReport, 'RTCStatsReport');

    // Of all, or of transceiver `t`'s streams of `type` and what belongs to them.
    function reportOf(p, rows, t, type) {
        const timestamp = g.performance.timeOrigin + g.performance.now();
        const mid = t ? entry(t).mid : null;
        const dropped = new Set();
        const kept = [];
        for (const row of rows) {
            if (row.mid !== undefined && t && (row.mid !== mid || row.type !== type)) dropped.add(row.id).add(row.playoutId);
            else kept.push(row);
        }
        const all = kept.filter((row) => !dropped.has(row.id) && !(row.localId && dropped.has(row.localId)));
        const sources = [];   // {mid, row}
        if (!p.closed && type !== 'inbound-rtp') {
            for (const each of t ? [t] : p.transceivers.values()) {
                const source = sourceRow(each);
                if (source) sources.push({ mid: entry(each).mid, row: source });
            }
        }
        for (const row of all) {
            row.timestamp = timestamp;
            if (row.mid === undefined) continue;
            if (row.type === 'outbound-rtp') {
                const source = sources.find((s) => s.mid === row.mid);
                if (source) row.mediaSourceId = source.row.id;
                continue;
            }
            for (const each of p.transceivers.values()) {
                if (each.last.mid === row.mid && each.receiver.track) row.trackIdentifier = each.receiver.track.id;
            }
        }
        for (const source of sources) all.push(Object.assign(source.row, { timestamp }));
        if (!t) {
            all.push({ id: 'P', type: 'peer-connection', timestamp, dataChannelsOpened: p.opened, dataChannelsClosed: p.ended });
        }
        return new RTCStatsReport(inside, all);
    }

    // A promise of the report; the answer comes to heardStats().
    function askStats(p, t, type) {
        if (p.closed) return inTask(() => reportOf(p, [], t, type));
        return new Promise((resolve) => {
            const id = ++p.asked;
            p.stats.set(id, (rows) => resolve(reportOf(p, rows, t, type)));
            p.native.requestStats(id);
        });
    }

    function heardStats(p, e) {
        const answer = p.stats.get(e.id);
        p.stats.delete(e.id);
        if (answer) answer(e.rows);
    }

    // The connection closed: nothing more comes.
    function closeStats(p) {
        const asked = Array.from(p.stats.values());
        p.stats.clear();
        for (const answer of asked) answer([]);
    }

    Object.assign(N.objects, { askStats, heardStats, closeStats });
    Object.assign(g, { RTCStatsReport });
})();
