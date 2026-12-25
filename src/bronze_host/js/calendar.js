// bro.calendar: calendar files, contacts and invitations opened and saved, and
// what many events have between two times. What an event, a rule and a zone are
// is brokit's require('calendar').

(function () {
    const office = globalThis.__bro_office;
    const kit = globalThis.require('calendar');
    const DAY = 86400000;

    const startsWith = (source, sign) => {
        const head = typeof source === 'string' ? source.slice(0, 400) : String.fromCharCode.apply(null, source.subarray(0, 400));
        return head.replace(/^(\ufeff|\u00ef\u00bb\u00bf)?\s*/, '').slice(0, sign.length).toUpperCase() === sign;
    };
    const bytesOf = (source) => source instanceof Uint8Array ? source : ArrayBuffer.isView(source) ? new Uint8Array(source.buffer, source.byteOffset, source.byteLength) : new Uint8Array(source);

    const open = (source) => {
        const isText = typeof source === 'string' && /^\ufeff?\s*BEGIN:/i.test(source), data = isText ? source : bytesOf(typeof source === 'string' ? office.readFile(source) : source);
        if (startsWith(data, 'BEGIN:VCARD')) return { name: '', method: '', events: [], cards: kit.parseCards(data) };
        if (startsWith(data, 'BEGIN:VCALENDAR')) return { ...kit.parse(data), cards: [] };
        const message = globalThis.require('mail').parse(data), found = kit.fromMail(message);
        if (!found) throw new Error('bro.calendar.open: this is no calendar, no contact and no mail with an invitation');
        return { ...found, cards: [], mail: message };
    };

    // What is given as one thing, a list, or what `open` answered, as a list.
    const listOf = (x) => Array.isArray(x) ? x.flatMap(listOf) : x instanceof kit.Event || x instanceof kit.Card ? [x] : x && Array.isArray(x.events) ? [...x.events, ...(x.cards || [])] : [];
    const eventsOf = (x) => {
        const list = listOf(x).filter((e) => e instanceof kit.Event);
        if (!list.length && !(Array.isArray(x) || (x && Array.isArray(x.events)))) throw new TypeError('bro.calendar: events are needed, or what `open` answered');
        return list;
    };

    const text = (items, options) => {
        const list = listOf(items), cards = list.filter((x) => x instanceof kit.Card);
        if (!cards.length) return kit.build(eventsOf(items), options);
        if (cards.length !== list.length) throw new TypeError('bro.calendar: events and contacts go into files of their own');
        return kit.buildCards(cards);
    };

    const between = (events, from, to, options = {}) => eventsOf(events).flatMap((e) => e.occurrences(from, to, options)).map((x) => ({
        summary: x.event.summary, location: x.event.location, start: x.start.toDate(options.zone), end: x.end.toDate(options.zone), allDay: x.start.allDay, event: x.event, instance: x.instance, changed: x.changed,
    })).sort((a, b) => a.start - b.start || a.end - b.end);

    const next = (events, options = {}) => {
        const { after = new Date(), count = 1, ...rest } = options, from = kit.time(after, rest.zone).toUtc(rest.zone), list = eventsOf(events);
        let found = [];
        for (const days of [2, 40, 400, 4000, 40000]) {
            found = between(list, from, from + days * DAY, rest).filter((x) => +x.start >= from);
            if (found.length >= count) break;
        }
        return found.slice(0, count);
    };

    globalThis.bro.calendar = {
        open, text, between, next,
        save: (path, items, options) => {
            office.writeFile(path, new globalThis.TextEncoder().encode(text(items, options)));
        },
        event: (options) => kit.event(options),
        card: (options) => kit.card(options),
    };
})();
