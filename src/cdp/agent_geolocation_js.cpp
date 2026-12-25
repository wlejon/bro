// The agent's navigator.geolocation: where a client says the page is. bro has
// none of its own, so a page sees one only while a client gives it a place.

#include "cdp/agent_js.h"

namespace bro::cdp {

const char* const kAgentGeolocation = R"JS(
// ---- geolocation ------------------------------------------------------------

const watches = new Map();             // id -> { ok, fail }
let nextWatch = 1;
let geolocationText = 'null';          // config.geolocation, as the page last had it

class GeolocationPositionError {
  constructor(code, message) { this.code = code; this.message = message; }
  get PERMISSION_DENIED() { return 1; }
  get POSITION_UNAVAILABLE() { return 2; }
  get TIMEOUT() { return 3; }
}

function tellPosition(w) {
  const here = config.geolocation;
  if (!here || here.state !== 'granted') {
    if (w.fail) w.fail(new GeolocationPositionError(1, 'User denied Geolocation'));
  } else if (!here.coords) {
    if (w.fail) w.fail(new GeolocationPositionError(2, 'Position unavailable'));
  } else {
    w.ok({ coords: { altitude: null, altitudeAccuracy: null, heading: null, speed: null, ...here.coords }, timestamp: Date.now() });
  }
}

function listener(name, ok, fail) {
  if (typeof ok !== 'function') throw new TypeError(name + ': the first argument must be a function');
  return { ok, fail: typeof fail === 'function' ? fail : null };
}

const geolocation = {
  getCurrentPosition(ok, fail) {
    const w = listener('getCurrentPosition', ok, fail);
    G.setTimeout(() => tellPosition(w), 0);
  },
  watchPosition(ok, fail) {
    const id = nextWatch++;
    watches.set(id, listener('watchPosition', ok, fail));
    G.setTimeout(() => { if (watches.has(id)) tellPosition(watches.get(id)); }, 0);
    return id;
  },
  clearWatch(id) { watches.delete(id); },
  get [Symbol.toStringTag]() { return 'Geolocation'; },
};

function syncGeolocation() {
  const text = stringify(config.geolocation || null);
  if (text === geolocationText) return;
  geolocationText = text;
  if (config.geolocation) {
    Object.defineProperty(G.navigator, 'geolocation', { value: geolocation, configurable: true, enumerable: true });
  } else {
    delete G.navigator.geolocation;
  }
  for (const id of Array.from(watches.keys()))
    G.setTimeout(() => { if (watches.has(id)) tellPosition(watches.get(id)); }, 0);
}

// The next document's navigator starts without it.
onReset.push(() => {
  watches.clear();
  geolocationText = 'null';
  syncGeolocation();
});
)JS";

}  // namespace bro::cdp
