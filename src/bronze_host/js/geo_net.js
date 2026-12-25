// bro.geo's networks, rounds, OpenStreetMap and NMEA (docs/geo-net-api.js) over
// src/geo/bind/native_geo_net.cpp.

(function () {
    const N = globalThis.__bro_geo, geo = globalThis.bro.geo;
    const { num } = N.kit;
    const isBytes = (v) => v instanceof ArrayBuffer || ArrayBuffer.isView(v);

    // Places as numbers in turn: [lon, lat] pairs, { lon, lat }, or a layer of points.
    function flat(places, what) {
        if (ArrayBuffer.isView(places)) return places;
        if (places instanceof N.Layer) {
            const c = places.centroid();
            return c;
        }
        if (!Array.isArray(places)) throw new TypeError(`${what}: an array of places or a GeoLayer is needed`);
        const out = new Float64Array(places.length * 2);
        places.forEach((p, i) => {
            out[i * 2] = Array.isArray(p) ? p[0] : p.lon !== undefined ? p.lon : p.x;
            out[i * 2 + 1] = Array.isArray(p) ? p[1] : p.lat !== undefined ? p.lat : p.y;
        });
        return out;
    }
    const reachOf = (o) => num(o && o.reach, 1000);

    // ---- networks -------------------------------------------------------------------------

    function network(source, options) {
        const o = options || {};
        if (source instanceof N.Layer) return N.networkOfLayer(source, typeof o.speed === 'string' ? o.speed : '', o.oneway || '', num(o.speed, 50));
        if (typeof source !== 'string' && !isBytes(source)) throw new TypeError('bro.geo.network: a path or bytes of an OpenStreetMap file, or a GeoLayer of lines, is needed');
        const speeds = o.speeds || {}, names = Object.keys(speeds);
        return N.networkOfOsm(source, o.by || 'car', names, names.map((n) => speeds[n]), num(o.top, 0), num(o.signals, o.by === 'foot' ? 0 : 6));
    }
    const openNetwork = (source) => N.networkOfBytes(source);

    // How a turn is said.
    function turnName(t) {
        const a = Math.abs(t), side = t > 0 ? 'right' : 'left';
        return a < 20 ? 'straight' : a < 50 ? `slight ${side}` : a < 125 ? side : a < 165 ? `sharp ${side}` : 'back';
    }

    const add = (name, value) => Object.defineProperty(N.Network.prototype, name, { value, writable: true, configurable: true });
    add('route', function (places, options) {
        const r = this._route(flat(places, 'GeoNetwork.route'), reachOf(options));
        if (!r) return null;
        r.steps.forEach((s, i) => { s.direction = i ? turnName(s.turn) : 'start'; });
        const { xy } = r;
        r.layer = N.build(xy, null, new Uint32Array([0, xy.length / 2]), new Uint8Array([1]), new Uint32Array([0, 1]), 4326);
        r.layer.name = 'route';
        r.layer.set(0, 'seconds', r.seconds).set(0, 'metres', r.metres);
        return r;
    });
    add('matrix', function (from, to, options) {
        const a = flat(from, 'GeoNetwork.matrix');
        return this._matrix(a, to ? flat(to, 'GeoNetwork.matrix') : a, reachOf(options));
    });
    add('snap', function (place, options) { return this._snap(place, reachOf(options)); });
    add('isochrones', function (place, minutes, options) {
        const list = Array.isArray(minutes) ? minutes : [minutes];
        return this._isochrones(place, list.map((m) => m * 60), num(options && options.offRoad, 4), reachOf(options));
    });
    add('reached', function (place, minutes, options) { return this._reached(place, minutes * 60, reachOf(options)); });
    add('match', function (track, options) {
        const o = options || {};
        const xy = track instanceof N.Layer ? track.arrays().xy : flat(track, 'GeoNetwork.match');
        const sigma = num(o.error, 8);
        return this._match(xy, sigma, num(o.reach, Math.max(35, sigma * 5)));
    });
    add('save', function (path) { N.writeFile(path, this.bytes()); });

    // ---- rounds --------------------------------------------------------------------------------

    // Seconds from each to each: a matrix as it is given, a network's, or as the crow
    // flies at a speed.
    function costsOf(places, o) {
        const m = o.matrix;
        if (m) {
            const v = m.seconds || (Array.isArray(m[0]) ? m.flat() : m);
            const n = Math.round(Math.sqrt(v.length));
            if (n * n !== v.length || (places && n < places.length / 2)) throw new RangeError('bro.geo: the matrix must be square, with a row for each place');
            return { cost: v, n };
        }
        if (o.network) return { cost: o.network.matrix(places, null, o).seconds, n: places.length / 2 };
        const n = places.length / 2, speed = num(o.speed, 50) / 3.6, cost = new Float64Array(n * n);
        for (let i = 0; i < n; i++) {
            for (let j = 0; j < n; j++) if (i !== j) cost[i * n + j] = N.distance([places[i * 2], places[i * 2 + 1]], [places[j * 2], places[j * 2 + 1]]) / speed;
        }
        return { cost, n };
    }

    // One round past every place: from the first and back, or on to the last.
    function tour(places, options) {
        const o = options || {};
        const xy = places ? flat(places, 'bro.geo.tour') : null, { cost, n } = costsOf(xy, o);
        const end = o.end === 'last' ? n - 1 : 0;
        const stops = [];
        for (let i = 1; i < n; i++) if (i !== end || end === 0) stops.push(i, 0, 0, 0, Infinity);
        const plan = N.tours(cost, n, stops, [Infinity, 0, Infinity, Infinity, 0, end], o.end === 'any', 0, num(o.steps, 0), num(o.seed, 1));
        if (plan.left.length) throw new Error(`bro.geo.tour: there is no way to ${plan.left.length} of the places`);
        const row = (k) => stops[k * 5];
        const order = [0, ...Array.from(plan.rounds[0], row)];
        if (end) order.push(end);
        return { order, seconds: plan.cost };
    }

    // Many vehicles, with loads, times and places to be at them.
    function plan(jobs, options) {
        const o = options || {};
        const vehicles = o.vehicles || [{}];
        const depots = [], at = [];
        const placeOf = (p) => (Array.isArray(p) ? p : [p.lon, p.lat]);
        const depot = (p) => {
            const [x, y] = placeOf(p);
            let i = depots.findIndex((d) => d[0] === x && d[1] === y);
            if (i < 0) i = depots.push([x, y]) - 1;
            return i;
        };
        const fleet = vehicles.map((v) => {
            const start = v.start || o.depot;
            if (!start) throw new TypeError('bro.geo.plan: a { depot }, or a start for each vehicle, is needed');
            const from = depot(start), to = depot(v.end || start);
            return [num(v.capacity, Infinity), num(v.from, 0) * 60, num(v.to, Infinity) * 60, num(v.most, Infinity) * 60, from, to];
        });
        for (const d of depots) at.push(...d);
        for (const j of jobs) at.push(...placeOf(Array.isArray(j) ? j : j.at || j));
        const { cost, n } = costsOf(new Float64Array(at), o);
        const stops = jobs.flatMap((j, i) => [depots.length + i, num(j.load, 0), num(j.service, 0) * 60, j.window ? j.window[0] * 60 : 0, j.window ? j.window[1] * 60 : Infinity]);
        const p = N.tours(cost, n, stops, fleet.flat(), o.open === true, num(o.vehicleCost, 0) * 60, num(o.steps, 0), num(o.seed, 1));
        const rounds = Array.from(p.rounds, (r, k) => {
            // When it is where, in minutes, with the waits for a window to open.
            const [, from, , , start, home] = fleet[k];
            let t = from, last = start, load = 0;
            const visits = Array.from(r, (i) => {
                const [row, l, service, opens] = stops.slice(i * 5, i * 5 + 4);
                const arrives = t + cost[last * n + row];
                const begins = Math.max(arrives, opens);
                t = begins + service;
                last = row;
                load += l;
                return { job: i, arrives: arrives / 60, waits: (begins - arrives) / 60, leaves: t / 60 };
            });
            if (visits.length && !o.open) t += cost[last * n + home];
            return { vehicle: k, visits, load, ends: t / 60 };
        });
        return { rounds: rounds.filter((r) => r.visits.length), left: Array.from(p.left), minutes: p.cost / 60 };
    }

    // ---- OpenStreetMap and receivers ------------------------------------------------------------------

    // { highway: true, building: ['house', 'yes'], amenity: 'school' }
    function readOsm(source, options) {
        const o = options || {};
        const rules = [];
        for (const [k, v] of Object.entries(o.where || {})) {
            if (v === true) rules.push(k);
            else for (const x of Array.isArray(v) ? v : [v]) rules.push(`${k}=${x}`);
        }
        const kinds = o.kinds || ['points', 'lines', 'areas'];
        return N.osm(source, rules, o.tags || [], kinds.includes('points'), kinds.includes('lines'), kinds.includes('areas'), o.bounds);
    }

    function readNmea(source) {
        const text = typeof source === 'string' && !/[$\n]/.test(source) ? N.readRange(source, 0, 1e9) : source;
        if (!text) throw new Error(`bro.geo.readNmea: there is no file '${source}'`);
        return N.nmea(text);
    }

    // Points in order as one line, for GPX and for matching.
    function trackOf(points, name) {
        const { xy, z } = points.arrays(), n = xy.length / 2;
        const l = N.build(xy, z, new Uint32Array([0, n]), new Uint8Array([1]), new Uint32Array([0, 1]), points.crs);
        l.name = name || points.name;
        return l;
    }

    Object.assign(geo, { network, openNetwork, tour, plan, readOsm, readNmea, trackOf, GeoNetwork: N.Network });
})();
