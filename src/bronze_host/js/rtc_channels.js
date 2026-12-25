// RTCDataChannel, over a connection's native channels. js/rtc_connection.js has what is
// here from `__bro_rtc.objects`.
//
// The streams of an association are its two ends' in turn: the DTLS client has
// the even ones. Channels made before it is up get theirs with it; one made
// later has it at once, from here.
(function () {
    'use strict';

    const g = globalThis;
    const N = g.__bro_rtc;
    const {
        state, own, guard, inside, tell, fire, checked, whole, RTCError, RTCErrorEvent, RTCDataChannelEvent, sctpConnected,
    } = N.objects;
    const { domError, report, missing, tag, handler } = g.__bro_media.shared;

    const lengthOf = (text) => new g.TextEncoder().encode(text).length;
    const MOST = 65535;         // of a label, a number, and one more than the last stream
    const PRIORITIES = ['very-low', 'low', 'medium', 'high'];

    class RTCDataChannel extends EventTarget {
        constructor(key, c) {
            guard(key);
            super();
            state.set(this, c);
            c.object = this;
        }
        get label() { return own(this, RTCDataChannel).label; }
        get protocol() { return own(this, RTCDataChannel).protocol; }
        get ordered() { return own(this, RTCDataChannel).ordered; }
        get maxPacketLifeTime() { return own(this, RTCDataChannel).maxPacketLifeTime; }
        get maxRetransmits() { return own(this, RTCDataChannel).maxRetransmits; }
        get negotiated() { return own(this, RTCDataChannel).negotiated; }
        get id() { return own(this, RTCDataChannel).stream; }
        get readyState() { return own(this, RTCDataChannel).state; }
        get priority() { return own(this, RTCDataChannel).priority; }
        get bufferedAmount() { return amountOf(own(this, RTCDataChannel)); }
        get bufferedAmountLowThreshold() { return own(this, RTCDataChannel).threshold; }
        set bufferedAmountLowThreshold(v) {
            const c = own(this, RTCDataChannel);
            c.threshold = Number(v) >>> 0;
            if (!c.p.closed) c.p.native.setThreshold(c.id, c.threshold);
        }
        get binaryType() { return own(this, RTCDataChannel).binary; }
        set binaryType(v) {
            const c = own(this, RTCDataChannel);
            if (v === 'blob' || v === 'arraybuffer') c.binary = v;
        }
        send(data) {
            const c = own(this, RTCDataChannel);
            if (c.state !== 'open') throw domError('InvalidStateError', 'send: the channel is ' + c.state);
            const isBlob = typeof g.Blob === 'function' && data instanceof g.Blob;
            const isBytes = data instanceof ArrayBuffer || ArrayBuffer.isView(data);
            const what = isBlob || isBytes ? data : String(data);
            if (!isBlob && !c.waiting.length) {
                sendNow(c, what);
                return;
            }
            // A blob has to be read first, and what comes after it waits for it.
            const item = {
                data: isBytes ? new Uint8Array(ArrayBuffer.isView(data)
                    ? data.buffer.slice(data.byteOffset, data.byteOffset + data.byteLength) : data.slice(0)) : what,
                size: isBlob ? data.size : isBytes ? data.byteLength : lengthOf(what),
            };
            const most = c.p.sctp ? c.p.sctp.maxMessageSize : Infinity;
            if (item.size > most) throw new TypeError('send: the message is larger than the other end takes');
            c.waiting.push(item);
            if (!isBlob) return;
            item.data = null;
            data.arrayBuffer().then((bytes) => { item.data = new Uint8Array(bytes); }, (e) => {
                report(e);
                c.waiting.splice(c.waiting.indexOf(item), 1);
            }).then(() => sendWaiting(c));
        }
        close() {
            const c = own(this, RTCDataChannel);
            if (c.state === 'closing' || c.state === 'closed') return;
            amountOf(c);
            c.state = 'closing';
            c.ours = true;
            if (!c.waiting.length) c.p.native.closeChannel(c.id);
        }
    }
    tag(RTCDataChannel, 'RTCDataChannel');
    for (const type of ['open', 'message', 'bufferedamountlow', 'error', 'closing', 'close']) handler(RTCDataChannel, type);

    // A closed channel keeps what it had not sent.
    function amountOf(c) {
        if (c.state !== 'closed' && !c.p.closed) c.amount = c.p.native.buffered(c.id);
        let waits = 0;
        for (const item of c.waiting) waits += item.size;
        return c.amount + waits;
    }

    function sendNow(c, data) {
        const r = c.p.native.send(c.id, data);
        if (r === 1) throw new TypeError('send: the message is larger than the other end takes');
        if (r === 2) throw domError('OperationError', 'send: too much is waiting to be sent');
        c.amount = c.p.native.buffered(c.id);
    }

    function sendWaiting(c) {
        while (c.waiting.length && c.waiting[0].data !== null) {
            if (c.state === 'closed' || c.p.closed) return;   // they stay, and count
            const item = c.waiting.shift();
            try { sendNow(c, item.data); } catch (e) { report(e); }
        }
        if (!c.waiting.length && c.state === 'closing' && !c.p.closed) c.p.native.closeChannel(c.id);
    }

    function makeChannel(p, id, from, open) {
        const c = {
            p, id, object: null, label: from.label, protocol: from.protocol, ordered: from.ordered,
            maxPacketLifeTime: from.maxPacketLifeTime, maxRetransmits: from.maxRetransmits, negotiated: !!from.negotiated,
            priority: from.priority || 'low', stream: from.stream, state: open ? 'open' : 'connecting', told: false,
            ours: false, binary: 'arraybuffer', threshold: 0, amount: 0, waiting: [],
        };
        p.channels.set(id, c);
        ++p.opened;
        return new RTCDataChannel(inside, c);
    }

    function announce(c) {
        if (c.told || c.state === 'closing' || c.state === 'closed') return;
        c.told = true;
        c.state = 'open';
        fire(c.object, 'open');
    }

    // The next stream of our end that no channel has, or null: not while one is
    // on its way to being given one by the connection.
    function freeStream(p) {
        if (!p.sctp || p.sctp.state !== 'connected') return null;
        const taken = new Set();
        for (const c of p.channels.values()) {
            if (c.stream === null) return null;
            taken.add(c.stream);
        }
        for (let n = p.sctpClient ? 0 : 1; n < p.sctp.maxChannels; n += 2) if (!taken.has(n)) return n;
        throw domError('OperationError', 'createDataChannel: there is no id left');
    }

    // createDataChannel()
    function createChannel(p, label, init) {
        const i = init || {};
        const from = {
            label: String(label), protocol: i.protocol === undefined ? '' : String(i.protocol),
            ordered: i.ordered === undefined ? true : !!i.ordered,
            maxPacketLifeTime: missing(i.maxPacketLifeTime) ? null : whole(i.maxPacketLifeTime, MOST, 'maxPacketLifeTime'),
            maxRetransmits: missing(i.maxRetransmits) ? null : whole(i.maxRetransmits, MOST, 'maxRetransmits'),
            negotiated: !!i.negotiated, priority: i.priority === undefined ? 'low' : String(i.priority), stream: null,
        };
        const id = missing(i.id) ? null : whole(i.id, MOST, 'id');
        if (!PRIORITIES.includes(from.priority)) throw new TypeError("createDataChannel: '" + from.priority + "' is no priority");
        if (lengthOf(from.label) > MOST || lengthOf(from.protocol) > MOST) {
            throw new TypeError('createDataChannel: the label or the protocol is too long');
        }
        if (from.maxPacketLifeTime !== null && from.maxRetransmits !== null) {
            throw new TypeError('createDataChannel: only one of maxPacketLifeTime and maxRetransmits');
        }
        if (from.negotiated) {
            if (id === null) throw new TypeError('createDataChannel: a negotiated channel needs an id');
            if (id === MOST) throw new TypeError('createDataChannel: 65535 is not an id');
            from.stream = id;
            for (const c of p.channels.values()) {
                if (c.stream === id) throw domError('OperationError', 'createDataChannel: the id is taken');
            }
        } else {
            from.stream = freeStream(p);
        }
        return makeChannel(p, checked(p.native.createChannel(Object.assign({}, from, { id: from.stream }))), from, false);
    }

    function heardOfChannel(p, e) {
        if (e.kind === 'association') {
            // {client, most, streams: [{id, stream}]}
            p.sctpClient = e.client;
            for (const { id, stream } of e.streams) {
                const c = p.channels.get(id);
                if (c) c.stream = stream;
            }
            sctpConnected(p, e.most);
            return;
        }
        if (e.kind === 'channel') {
            // It can be sent on in the event already, and is said to be open after.
            const channel = makeChannel(p, e.id, e, true);
            const c = state.get(channel);
            tell(p.pc, new RTCDataChannelEvent('datachannel', { channel }));
            if (!p.closed) announce(c);
            return;
        }
        const c = p.channels.get(e.id);
        if (!c || c.state === 'closed') return;
        if (e.kind === 'open') {
            c.stream = e.stream;
            announce(c);
        } else if (e.kind === 'message') {
            let data = e.text;
            if (e.bytes) data = c.binary === 'blob' ? new g.Blob([e.bytes]) : e.bytes.buffer;
            tell(c.object, new g.MessageEvent('message', { data }));
        } else if (e.kind === 'low') {
            fire(c.object, 'bufferedamountlow');
        } else if (e.kind === 'closing') {
            if (c.state === 'closing') return;
            c.state = 'closing';
            fire(c.object, 'closing');
        } else if (e.kind === 'closed') {
            // One that we closed, and that ended well, has sent it all.
            if (c.ours && !e.message) c.amount = 0;
            c.state = 'closed';
            p.channels.delete(e.id);
            ++p.ended;
            if (e.message) {
                const error = new RTCError({ errorDetail: 'data-channel-failure' }, e.message);
                tell(c.object, new RTCErrorEvent('error', { error }));
            }
            fire(c.object, 'close');
        }
    }

    // The page closed the connection, and is not told of it.
    function closeChannels(p) {
        for (const c of p.channels.values()) {
            amountOf(c);
            c.state = 'closed';
        }
    }

    Object.assign(N.objects, { createChannel, heardOfChannel, closeChannels });
    Object.assign(g, { RTCDataChannel });
})();
