// The agent's half of Network and Fetch: the page's fetch() and, over it,
// XMLHttpRequest. What the engine loads itself is cdp_network.cpp's.

#include "cdp/agent_js.h"

namespace bro::cdp {

const char* const kAgentNetwork = R"JS(
// ---- requests -------------------------------------------------------------

const pageFetch = G.fetch;
const BODY_KEPT = 10 * 1024 * 1024;    // of one response
const BODIES_KEPT = 64 * 1024 * 1024;  // of all of them
const requests = new Map();            // id -> { url, postData, mime, body, size, done }
const paused = new Map();              // Fetch's request id -> { stage, answer, response }
let nextRequest = 1, nextPause = 1, bodiesSize = 0;

onReset.push(() => {
  requests.clear();
  bodiesSize = 0;
  releasePaused();
});

function releasePaused() {
  const waiting = Array.from(paused.values());
  paused.clear();
  for (const p of waiting) p.answer({ go: 'on' });
}

A.configure = (text) => {
  const before = config;
  config = parse(text);
  if (config.dom) watchDocument();
  else if (before.dom) unwatchDocument();
  if (before.css && !config.css) releaseForced();
  if (before.fetch && !config.fetch) releasePaused();
  syncGeolocation();
  syncOnline(true);
};

// navigator.onLine, and the event that says it changed.
let shownOffline = false;
function syncOnline(tell) {
  const offline = !!config.offline;
  if (offline === shownOffline) return;
  shownOffline = offline;
  Object.defineProperty(G.navigator, 'onLine', { value: !offline, configurable: true, enumerable: true, writable: true });
  if (tell) G.setTimeout(() => G.dispatchEvent(new G.Event(offline ? 'offline' : 'online')), 0);
}
// The next document's navigator starts online.
onReset.push(() => { shownOffline = false; syncOnline(false); });

const headersJson = (headers) => {
  const out = {};
  headers.forEach((value, name) => { out[name] = value; });
  return out;
};
const headersList = (headers) => {
  const out = [];
  headers.forEach((value, name) => { out.push({ name, value }); });
  return out;
};
const headersFrom = (list) => {
  const headers = new G.Headers();
  for (const { name, value } of list) headers.append(name, value);
  return headers;
};

function absolute(url) {
  try { return new URL(url, G.document.baseURI).href; } catch (e) { return String(url); }
}

const patternRe = new Map();
function patternMatches(pattern, url) {
  let re = patternRe.get(pattern);
  if (!re) {
    // '*' any run, '?' any one, '\' makes the next one itself.
    const source = pattern.replace(/\\(.)|([*])|([?])|([.+^${}()|[\]\\\/])/g, (m, escaped, star, one, special) =>
      escaped ? (/\w/.test(escaped) ? escaped : '\\' + escaped) : star ? '.*' : one ? '.' : '\\' + special);
    re = new RegExp('^' + source + '$');
    patternRe.set(pattern, re);
  }
  return re.test(url);
}

function intercepts(url, stage) {
  if (!config.fetch) return false;
  return config.fetch.some((p) => (p.requestStage || 'Request') === stage && patternMatches(p.urlPattern || '*', url) &&
                                  (!p.resourceType || p.resourceType === 'Fetch' || p.resourceType === 'XHR'));
}

// Hands the request to whoever intercepts and waits for what they decide.
function pause(stage, request, networkId, response) {
  return new Promise((answer) => {
    const requestId = native.compartment + '.i' + nextPause++;
    paused.set(requestId, { stage, answer, response });
    const event = { requestId, networkId, request, frameId: frame.frameId, resourceType: 'Fetch' };
    if (response) {
      event.responseStatusCode = response.status;
      event.responseStatusText = response.statusText || '';
      event.responseHeaders = headersList(response.headers);
    }
    send('Fetch.requestPaused', event);
  });
}

function answerPaused(p, decision) {
  const entry = paused.get(p.requestId);
  if (!entry) throw new CdpError('Invalid InterceptionId.', -32602);
  paused.delete(p.requestId);
  entry.answer(decision);
}
methods['Fetch.continueRequest'] = (p) => answerPaused(p, { go: 'on', change: p });
methods['Fetch.continueResponse'] = (p) => answerPaused(p, { go: 'on', change: p });
methods['Fetch.continueWithAuth'] = (p) => answerPaused(p, { go: 'on' });
methods['Fetch.failRequest'] = (p) => answerPaused(p, { go: 'fail', reason: p.errorReason });
methods['Fetch.fulfillRequest'] = (p) => answerPaused(p, { go: 'fulfill', with: p });
methods['Fetch.getResponseBody'] = async (p) => {
  const entry = paused.get(p.requestId);
  if (!entry) throw new CdpError('Invalid InterceptionId.', -32602);
  if (entry.stage !== 'Response') throw new CdpError('Can only get response body on requests captured after headers received.');
  const bytes = new Uint8Array(await entry.response.clone().arrayBuffer());
  return { body: native.base64(bytes), base64Encoded: true };
};

const failures = {
  Aborted: 'net::ERR_ABORTED', AccessDenied: 'net::ERR_ACCESS_DENIED', AddressUnreachable: 'net::ERR_ADDRESS_UNREACHABLE',
  BlockedByClient: 'net::ERR_BLOCKED_BY_CLIENT', BlockedByResponse: 'net::ERR_BLOCKED_BY_RESPONSE',
  ConnectionAborted: 'net::ERR_CONNECTION_ABORTED', ConnectionClosed: 'net::ERR_CONNECTION_CLOSED',
  ConnectionFailed: 'net::ERR_CONNECTION_FAILED', ConnectionRefused: 'net::ERR_CONNECTION_REFUSED',
  ConnectionReset: 'net::ERR_CONNECTION_RESET', InternetDisconnected: 'net::ERR_INTERNET_DISCONNECTED',
  NameNotResolved: 'net::ERR_NAME_NOT_RESOLVED', TimedOut: 'net::ERR_TIMED_OUT', Failed: 'net::ERR_FAILED' };

class Refused extends TypeError {
  constructor(reason) { super('Failed to fetch'); this.netError = failures[reason] || 'net::ERR_FAILED'; }
}

function fulfilled(p, url) {
  const empty = p.responseCode === 204 || p.responseCode === 205 || p.responseCode === 304;
  const response = new G.Response(empty || !p.body ? null : native.bytes(p.body), {
    status: p.responseCode, statusText: p.responsePhrase || '', headers: headersFrom(p.responseHeaders || []) });
  try { response.url = url; } catch (e) { /* read-only */ }
  return response;
}

// `response` with another body, and what `change` says of its head.
function remade(response, body, change) {
  const headers = change.responseHeaders ? headersFrom(change.responseHeaders) : new G.Headers(response.headers);
  return new G.Response(body, { status: change.responseCode || response.status, headers, url: response.url,
                                statusText: change.responsePhrase === undefined ? response.statusText : change.responsePhrase });
}

// ---- a slow network ---------------------------------------------------------

const wait = (ms) => new Promise((resolve) => { G.setTimeout(resolve, ms); });

// What a request waits before it goes: the latency, and its own bytes.
function uploadDelay(body) {
  const size = typeof body === 'string' ? body.length : body ? body.byteLength || body.size || 0 : 0;
  return (config.latency || 0) + (config.up > 0 ? size * 1000 / config.up : 0);
}

// The response with its body coming in at config.down bytes a second.
function slowed(response) {
  const perSecond = config.down;
  if (!(perSecond > 0) || !response.body || response.status < 200) return response;
  const reader = response.body.getReader(), step = Math.max(1024, Math.ceil(perSecond / 20));
  let left = null;
  const body = new G.ReadableStream({
    async pull(controller) {
      while (!left || left.length === 0) {
        const { done, value } = await reader.read();
        if (done) { controller.close(); return; }
        left = value;
      }
      const piece = left.subarray(0, step);
      left = left.subarray(piece.length);
      await wait(piece.length * 1000 / perSecond);
      controller.enqueue(piece);
    },
    cancel(reason) { return reader.cancel(reason); },
  });
  return remade(response, body, {});
}

const blockedUrl = (url) => (config.blocked || []).some((pattern) => patternMatches(pattern, url));

)JS";

const char* const kAgentRequests = R"JS(
const isText = (mime) => /^text\/|json|javascript|xml|x-www-form-urlencoded/.test(mime);

// Reads the page's response beside it: a clone, up to BODY_KEPT.
async function keepBody(id, entry, response) {
  const chunks = [];
  let size = 0;
  try {
    if (response.body && typeof response.body.getReader === 'function') {
      const reader = response.body.getReader();
      for (;;) {
        const { done, value } = await reader.read();
        if (done) break;
        size += value.length;
        if (size > BODY_KEPT) { chunks.length = 0; entry.dropped = true; } else if (!entry.dropped) chunks.push(value);
        if (config.network) send('Network.dataReceived', {
          requestId: id, timestamp: native.now(), dataLength: value.length, encodedDataLength: value.length });
      }
    } else {
      const bytes = new Uint8Array(await response.arrayBuffer());
      size = bytes.length;
      if (size > BODY_KEPT) entry.dropped = true;
      else chunks.push(bytes);
    }
  } catch (e) {
    failed(id, entry, e);
    return;
  }
  if (!entry.dropped) {
    const whole = new Uint8Array(chunks.reduce((n, c) => n + c.length, 0));
    let at = 0;
    for (const c of chunks) { whole.set(c, at); at += c.length; }
    entry.body = whole;
    bodiesSize += whole.length;
    for (const old of requests.values()) {
      if (bodiesSize <= BODIES_KEPT) break;
      if (old === entry || !old.body) continue;
      bodiesSize -= old.body.length;
      old.body = null;
      old.dropped = true;
    }
  }
  if (config.network) send('Network.loadingFinished', { requestId: id, timestamp: native.now(), encodedDataLength: size });
  entry.finish();
}

function failed(id, entry, error) {
  const canceled = !!error && error.name === 'AbortError';
  entry.dropped = true;
  if (config.network) send('Network.loadingFailed', {
    requestId: id, timestamp: native.now(), type: 'Fetch', canceled,
    errorText: canceled ? 'net::ERR_ABORTED' : (error && error.netError) || 'net::ERR_FAILED',
    ...(error && error.blocked ? { blockedReason: 'inspector' } : {}) });
  entry.finish();
}

// From `asked` (when it was, in seconds) to now, as ResourceTiming: what
// connecting took is not known here, and is part of the waiting.
function timingSince(asked, sent) {
  const now = native.now(), none = -1, sendAt = (sent - asked) * 1000, head = (now - asked) * 1000;
  return { requestTime: asked, proxyStart: none, proxyEnd: none, dnsStart: none, dnsEnd: none, connectStart: none,
           connectEnd: none, sslStart: none, sslEnd: none, workerStart: none, workerReady: none, workerFetchStart: none,
           workerRespondWithSettled: none, sendStart: sendAt, sendEnd: sendAt, pushStart: 0, pushEnd: 0,
           receiveHeadersStart: head, receiveHeadersEnd: head };
}

function received(id, url, response, timing) {
  const mime = (response.headers.get('content-type') || '').split(';')[0].trim();
  if (config.network) send('Network.responseReceived', {
    requestId: id, loaderId: frame.loaderId, timestamp: native.now(), type: 'Fetch', hasExtraInfo: false,
    frameId: frame.frameId, response: {
      url: response.url || url, status: response.status, statusText: response.statusText || '',
      headers: headersJson(response.headers), mimeType: mime, charset: '', connectionReused: false, connectionId: 0,
      encodedDataLength: 0, fromDiskCache: false, fromServiceWorker: false, fromPrefetchCache: false,
      timing, protocol: 'http/1.1', securityState: /^https:/.test(url) ? 'secure' : 'neutral' } });
  return mime;
}

async function tracedFetch(input, init) {
  const isRequest = typeof G.Request === 'function' && input instanceof G.Request;
  let url = absolute(isRequest ? input.url : input);
  let method = String((init && init.method) || (isRequest && input.method) || 'GET').toUpperCase();
  let headers = new G.Headers((init && init.headers) || (isRequest ? input.headers : undefined));
  for (const [name, value] of Object.entries(config.headers)) headers.set(name, String(value));
  const signal = (init && init.signal) || (isRequest ? input.signal : null);
  let body = init && init.body !== undefined ? init.body : undefined;
  const bodyText = typeof body === 'string' ? body : body instanceof URLSearchParams ? body.toString() : undefined;
  let changed = Object.keys(config.headers).length > 0;

  const id = native.compartment + '.f' + nextRequest++, born = generation;
  const request = { url, method, headers: headersJson(headers), initialPriority: 'High', referrerPolicy: 'strict-origin-when-cross-origin' };
  if (bodyText !== undefined) request.postData = bodyText;
  if (body !== undefined && body !== null) request.hasPostData = true;
  const entry = { url, postData: bodyText, mime: '', body: null, dropped: false, finish: null, again: [input, init] };
  const asked = native.now();
  let sent = asked;
  entry.done = new Promise((resolve) => {
    entry.finish = () => {
      resolve();
      if (entry.over) return;
      entry.over = true;
      if (born === generation) native.inFlight(-1);
    };
  });
  requests.set(id, entry);
  if (requests.size > 2000) requests.delete(requests.keys().next().value);
  native.inFlight(1);
  if (config.network) send('Network.requestWillBeSent', {
    requestId: id, loaderId: frame.loaderId, documentURL: frame.url, request, timestamp: native.now(), wallTime: native.wall(),
    initiator: { type: 'script' }, redirectHasExtraInfo: false, type: 'Fetch', frameId: frame.frameId, hasUserGesture: false });

  try {
    let response = null, wantsResponse = false;
    if (blockedUrl(url)) {
      const refused = new Refused('BlockedByClient');
      refused.blocked = true;
      throw refused;
    }
    if (intercepts(url, 'Request')) {
      const decision = await pause('Request', request, id, null);
      if (decision.go === 'fail') throw new Refused(decision.reason);
      if (decision.go === 'fulfill') response = fulfilled(decision.with, url);
      else if (decision.change) {
        const c = decision.change;
        wantsResponse = !!c.interceptResponse;
        if (c.url) url = c.url;
        if (c.method) method = c.method;
        if (c.headers) headers = headersFrom(c.headers);
        if (c.postData !== undefined) body = native.bytes(c.postData);
        changed = changed || !!(c.url || c.method || c.headers || c.postData !== undefined);
      }
    }
    if (!response) {
      if (config.offline) throw new Refused('InternetDisconnected');
      const delay = uploadDelay(body);
      if (delay > 0) {
        await wait(delay);
        if (signal && signal.aborted) throw signal.reason;
      }
      sent = native.now();
      if (!changed) {
        response = await pageFetch(input, init);
      } else {
        const options = { ...(init || {}), method, headers };
        if (signal) options.signal = signal;
        if (body !== undefined) options.body = body;
        response = isRequest ? await pageFetch(new G.Request(input, { url, ...options }), undefined)
                             : await pageFetch(url, options);
      }
      if (wantsResponse || intercepts(url, 'Response')) {
        const decision = await pause('Response', request, id, response);
        if (decision.go === 'fail') throw new Refused(decision.reason);
        if (decision.go === 'fulfill') response = fulfilled(decision.with, url);
        else if (decision.change && (decision.change.responseCode || decision.change.responseHeaders)) {
          response = remade(response, response.body, decision.change);
        }
      }
      response = slowed(response);
    }
    entry.mime = received(id, url, response, timingSince(asked, sent));
    // An event stream never ends: it is the page's alone.
    if (entry.mime !== 'text/event-stream' && typeof response.clone === 'function') {
      let copy = null;
      try { copy = response.clone(); } catch (e) { /* its body cannot be read twice */ }
      if (copy) {
        keepBody(id, entry, copy);
        return response;
      }
    }
    entry.dropped = true;
    if (config.network) send('Network.loadingFinished', { requestId: id, timestamp: native.now(), encodedDataLength: 0 });
    entry.finish();
    return response;
  } catch (e) {
    failed(id, entry, e);
    throw e;
  }
}

if (typeof pageFetch === 'function') {
  A.fetch = function fetch(input, init) {
    const listening = config.network || config.fetch || config.offline || config.latency > 0 || config.down > 0 ||
                      config.up > 0 || Object.keys(config.headers).length > 0;
    return listening ? tracedFetch(input, init) : pageFetch(input, init);
  };
}

// ---- WebSockets -------------------------------------------------------------
// What brokit's WebSocket (websocket.js) reaches the network through, looked up
// on the global at every call: each passes on what it was given.

const wsConnect = G.__brokit_ws_connect, wsRecv = G.__brokit_ws_recv, wsSend = G.__brokit_ws_send;
const sockets = new Set();             // ids told of and not closed yet
const socketId = (id) => native.compartment + '.w' + id;

function socketFrame(method, id, binary, data) {
  const tell = (bytes) => send(method, { requestId: socketId(id), timestamp: native.now(), response: {
    opcode: binary ? 2 : 1, mask: method === 'Network.webSocketFrameSent',
    payloadData: binary ? native.base64(bytes) : String(data) } });
  if (!binary) return tell(null);
  if (typeof data.arrayBuffer === 'function') { data.arrayBuffer().then((b) => tell(new Uint8Array(b))); return; }
  tell(ArrayBuffer.isView(data) ? data : new Uint8Array(data));
}

function socketClosed(id, error) {
  if (!sockets.delete(id) || !config.network) return;
  const at = { requestId: socketId(id), timestamp: native.now() };
  if (error) send('Network.webSocketFrameError', { ...at, errorMessage: error });
  send('Network.webSocketClosed', at);
}

if (typeof wsConnect === 'function' && typeof wsRecv === 'function' && typeof wsSend === 'function') {
  A.__brokit_ws_connect = function (url, protocols) {
    const made = wsConnect(url, protocols);
    if (!config.network) return made;
    const id = made.id, requestId = socketId(id);
    sockets.add(id);
    const headers = protocols ? { 'Sec-WebSocket-Protocol': protocols } : {};
    send('Network.webSocketCreated', { requestId, url, initiator: { type: 'script' } });
    send('Network.webSocketWillSendHandshakeRequest', {
      requestId, timestamp: native.now(), wallTime: native.wall(), request: { headers } });
    made.promise.then((agreed) => {
      if (config.network && sockets.has(id)) send('Network.webSocketHandshakeResponseReceived', {
        requestId, timestamp: native.now(), response: { status: 101, statusText: 'Switching Protocols',
          headers: agreed && agreed.protocol ? { 'Sec-WebSocket-Protocol': agreed.protocol } : {} } });
    }, (e) => socketClosed(id, String((e && e.message) || 'Connection failed')));
    return made;
  };
  A.__brokit_ws_recv = function (id) {
    const msg = wsRecv(id);
    if (msg === null || !sockets.has(id)) return msg;
    if (msg.type === 'close') socketClosed(id);
    else if (config.network && msg.type === 'message') socketFrame('Network.webSocketFrameReceived', id, !!msg.binary, msg.data);
    else if (msg.type === 'error') socketClosed(id, String(msg.data));
    return msg;
  };
  A.__brokit_ws_send = function (id, data, binary) {
    if (config.network && sockets.has(id)) socketFrame('Network.webSocketFrameSent', id, !!binary, data);
    return wsSend(id, data, binary);
  };
  onReset.push(() => sockets.clear());
}

function requestOf(id) {
  const entry = requests.get(id);
  if (!entry) throw new CdpError('No resource with given identifier found');
  return entry;
}
methods['Network.getResponseBody'] = async (p) => {
  const entry = requestOf(p.requestId);
  await entry.done;
  if (!entry.body) throw new CdpError('No data found for resource with given identifier');
  if (isText(entry.mime)) return { body: new TextDecoder().decode(entry.body), base64Encoded: false };
  return { body: native.base64(entry.body), base64Encoded: true };
};
methods['Network.searchInResponseBody'] = async (p) => {
  const entry = requestOf(p.requestId);
  await entry.done;
  if (!entry.body) throw new CdpError('No data found for resource with given identifier');
  const query = String(p.query), result = [];
  let wanted;
  try {
    wanted = new RegExp(p.isRegex ? query : query.replace(/[.*+?^${}()|[\]\\]/g, '\\$&'), p.caseSensitive ? '' : 'i');
  } catch (e) { throw new CdpError('Invalid regular expression', -32602); }
  if (isText(entry.mime)) new TextDecoder().decode(entry.body).split('\n').forEach((lineContent, lineNumber) => {
    if (wanted.test(lineContent)) result.push({ lineNumber, lineContent });
  });
  return { result };
};
// The same request once more, as the page made it.
methods['Network.replayXHR'] = (p) => {
  const [input, init] = requestOf(p.requestId).again;
  if (init && init.body && typeof init.body === 'object' && typeof init.body.getReader === 'function')
    throw new CdpError('The request\'s body was a stream, which is read once');
  A.fetch(typeof input === 'object' && typeof input.clone === 'function' && !input.bodyUsed ? input.clone() : input,
          init ? { ...init, signal: undefined } : init).catch(() => {});
};
// As the page would fetch it, its permissions included; the page's own events
// say nothing of it.
methods['Network.loadNetworkResource'] = async (p) => {
  if (!p.url) throw new CdpError('Invalid parameters: url is a string', -32602);
  try {
    if (config.offline) throw new Refused('InternetDisconnected');
    const response = await pageFetch(absolute(p.url));
    const stream = native.stream(new Uint8Array(await response.arrayBuffer()));
    return { resource: { success: response.ok, httpStatusCode: response.status, stream, headers: headersJson(response.headers) } };
  } catch (e) {
    const offline = e instanceof Refused;
    return { resource: { success: false, netError: offline ? -106 : -2, netErrorName: offline ? e.netError : 'net::ERR_FAILED' } };
  }
};
methods['Network.getRequestPostData'] = (p) => {
  const entry = requestOf(p.requestId);
  if (entry.postData === undefined) throw new CdpError('No post data available for the request');
  return { postData: entry.postData };
};
)JS";

}  // namespace bro::cdp
