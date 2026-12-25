/**
 * =============================================================================
 * WebRTC API Reference - Calls and data between two pages, without a server between
 * =============================================================================
 *
 * The web's RTCPeerConnection, which talks to browsers and to other bro apps.
 * What it is made of:
 *   - offers and answers (JSEP), implicit descriptions, rollback, trickled
 *     candidates and `restartIce()`: perfect negotiation works as written for
 *     browsers. The app carries the descriptions and candidates to the other
 *     end by a way of its own, such as a WebSocket.
 *   - ICE over UDP, with STUN and TURN servers. Servers over TCP or TLS
 *     (`stuns:`, `turns:`, `?transport=tcp`) are taken and not used.
 *   - data channels, reliable or not
 *   - sound as Opus, pictures as VP8 or VP9. Lost packets are asked for again,
 *     and what stays lost is filled in, or a whole picture asked for. The rate
 *     of the pictures follows the loss and the delay the other end reports.
 *
 * Tracks to send: the microphone (`getUserMedia`), a Web Audio graph
 * (`AudioContext.createMediaStreamDestination()`), and `captureStream()` of a
 * canvas or a media element (docs/media-recorder-api.js). A track that arrives
 * is played by an <audio> or <video> element's `srcObject`, heard in a graph
 * with `createMediaStreamSource()`, or recorded with MediaRecorder.
 *
 * Permissions: opening a connection needs `net` (docs/apps.md); refused, the
 * constructor throws. The other end is told this machine's addresses only when
 * the app has `mic` or `camera`; without them it is given mDNS names
 * (`<uuid>.local`), which only machines of the same network can resolve.
 *
 * Differs from browsers: of several `sendEncodings` the first is sent, with
 * its `active`, `maxBitrate` and `scaleResolutionDownBy`. `sender.dtmf` is
 * null. Certificates are ECDSA P-256. New ICE servers given to
 * `setConfiguration()` are for the transports made after it. Pages only: not
 * in a Worker, and not in a build without the `net` pack.
 *
 * Not described below, as they are the web's: RTCSessionDescription,
 * RTCIceCandidate, RTCCertificate, RTCError, RTCErrorEvent, RTCTrackEvent,
 * RTCDataChannelEvent, RTCPeerConnectionIceEvent, RTCDtlsTransport and
 * RTCSctpTransport.
 *
 * @example
 *   // --- A call, by perfect negotiation -----------------------------------------
 *   // `signal` is the app's own way to the other end: send(object), onmessage.
 *   // One of the two ends is `polite`: it gives way when both offer at once.
 *   const pc = new RTCPeerConnection({ iceServers: [{ urls: 'stun:stun.example.org' }] });
 *   let making = false, ignored = false;
 *   pc.onnegotiationneeded = async () => {
 *     making = true;
 *     await pc.setLocalDescription();
 *     signal.send({ description: pc.localDescription });
 *     making = false;
 *   };
 *   pc.onicecandidate = ({ candidate }) => signal.send({ candidate });
 *   pc.ontrack = ({ streams }) => { audio.srcObject = streams[0]; audio.play(); };
 *   signal.onmessage = async ({ description, candidate }) => {
 *     if (description) {
 *       const clash = description.type === 'offer' && (making || pc.signalingState !== 'stable');
 *       ignored = !polite && clash;
 *       if (ignored) return;
 *       await pc.setRemoteDescription(description);
 *       if (description.type === 'offer') {
 *         await pc.setLocalDescription();
 *         signal.send({ description: pc.localDescription });
 *       }
 *     } else if (candidate && !ignored) {
 *       await pc.addIceCandidate(candidate);
 *     }
 *   };
 *   const mic = await navigator.mediaDevices.getUserMedia({ audio: true });
 *   for (const track of mic.getTracks()) pc.addTrack(track, mic);
 *
 * @example
 *   // --- Data -------------------------------------------------------------------
 *   const channel = pc.createDataChannel('moves', { ordered: false, maxRetransmits: 0 });
 *   channel.onopen = () => channel.send(new Uint8Array([1, 2, 3]));
 *   channel.onmessage = ({ data }) => console.log(data);   // a string or an ArrayBuffer
 *   // at the other end
 *   pc.ondatachannel = ({ channel }) => { channel.onmessage = ({ data }) => channel.send(data); };
 */

/**
 * One end of a connection.
 *
 * Events: `negotiationneeded`, `icecandidate` (its `candidate` is null after
 * the last), `signalingstatechange`, `iceconnectionstatechange`,
 * `icegatheringstatechange`, `connectionstatechange`, `track` (an
 * RTCTrackEvent: receiver, track, streams, transceiver) and `datachannel`
 * (`channel`). Each has its `on` attribute. None comes after `close()`.
 */
class RTCPeerConnection extends EventTarget {

  /**
   * @param {Object} [configuration]
   * @param {Array<{urls: (string|string[]), username: (string|undefined), credential: (string|undefined)}>} [configuration.iceServers]
   *   `stun:host:port` and `turn:host:port`. A SyntaxError for another URL, an
   *   InvalidAccessError for a TURN server without username and credential.
   * @param {string} [configuration.iceTransportPolicy] 'all', or 'relay': only through TURN
   * @param {string} [configuration.bundlePolicy] 'balanced', 'max-compat' or 'max-bundle'
   * @param {RTCCertificate[]} [configuration.certificates] Left out: a new one
   */
  constructor(configuration) {}

  /**
   * @param {(string|Object)} algorithm `{ name: 'ECDSA', namedCurve: 'P-256' }`;
   *   another is a NotSupportedError. `expires`: milliseconds, at most 30 days.
   * @returns {Promise<RTCCertificate>}
   */
  static generateCertificate(algorithm) {}

  /**
   * 'stable', 'have-local-offer', 'have-remote-offer', 'have-local-pranswer',
   * 'have-remote-pranswer' or 'closed'.
   * @readonly
   * @type {string}
   */
  signalingState;

  /**
   * 'new', 'gathering' or 'complete'.
   * @readonly
   * @type {string}
   */
  iceGatheringState;

  /**
   * 'new', 'checking', 'connected', 'disconnected', 'failed' or 'closed'.
   * @readonly
   * @type {string}
   */
  iceConnectionState;

  /**
   * 'new', 'connecting', 'connected', 'disconnected', 'failed' or 'closed'.
   * @readonly
   * @type {string}
   */
  connectionState;

  /**
   * The pending one, or else the current one, with the candidates found so
   * far. `currentLocalDescription` and `pendingLocalDescription` are each alone.
   * @readonly
   * @type {RTCSessionDescription|null}
   */
  localDescription;

  /**
   * As `localDescription`, of the other end.
   * @readonly
   * @type {RTCSessionDescription|null}
   */
  remoteDescription;

  /**
   * @readonly
   * @type {boolean|null}
   */
  canTrickleIceCandidates;

  /**
   * What the data channels run over: transport, state, maxMessageSize,
   * maxChannels. Null before a description had them.
   * @readonly
   * @type {RTCSctpTransport|null}
   */
  sctp;

  /**
   * @param {Object} [options]
   * @param {boolean} [options.iceRestart]
   * @param {boolean} [options.offerToReceiveAudio] Adds a transceiver when there is none
   * @param {boolean} [options.offerToReceiveVideo]
   * @returns {Promise<{type: string, sdp: string}>}
   */
  createOffer(options) {}

  /**
   * @returns {Promise<{type: string, sdp: string}>}
   */
  createAnswer() {}

  /**
   * @param {{type: string, sdp: string}} [description] Left out, or without
   *   its `sdp`: the offer or the answer that is due. `{ type: 'rollback' }`
   *   takes an offer back.
   * @returns {Promise<void>}
   */
  setLocalDescription(description) {}

  /**
   * An offer that comes while there is a local one rolls that back. For bad SDP
   * it rejects with an RTCError whose `sdpLineNumber` says where.
   * @param {{type: string, sdp: string}} description
   * @returns {Promise<void>}
   */
  setRemoteDescription(description) {}

  /**
   * @param {(RTCIceCandidate|Object)} [candidate] Nothing, or an empty one:
   *   there are no more.
   * @returns {Promise<void>}
   */
  addIceCandidate(candidate) {}

  /**
   * The next offer looks for a way anew: `negotiationneeded` follows.
   */
  restartIce() {}

  /**
   * @returns {Object} The configuration, with what was left out
   */
  getConfiguration() {}

  /**
   * The bundlePolicy and the certificates have to stay as they are.
   * @param {Object} configuration
   */
  setConfiguration(configuration) {}

  /**
   * Send a track. An InvalidAccessError when it is sent already.
   * @param {MediaStreamTrack} track
   * @param {...MediaStream} streams Those the other end is told it belongs to
   * @returns {RTCRtpSender}
   */
  addTrack(track, ...streams) {}

  /**
   * @param {RTCRtpSender} sender
   */
  removeTrack(sender) {}

  /**
   * @param {(MediaStreamTrack|string)} trackOrKind A track, 'audio' or 'video'
   * @param {Object} [init]
   * @param {string} [init.direction] 'sendrecv', 'sendonly', 'recvonly' or 'inactive'
   * @param {MediaStream[]} [init.streams]
   * @param {Object[]} [init.sendEncodings] As in RTCRtpSender's parameters
   * @returns {RTCRtpTransceiver}
   */
  addTransceiver(trackOrKind, init) {}

  /**
   * @returns {RTCRtpSender[]}
   */
  getSenders() {}

  /**
   * @returns {RTCRtpReceiver[]}
   */
  getReceivers() {}

  /**
   * @returns {RTCRtpTransceiver[]}
   */
  getTransceivers() {}

  /**
   * @param {string} label
   * @param {Object} [init]
   * @param {boolean} [init.ordered] Default true
   * @param {number} [init.maxRetransmits] So many more tries for a lost message
   * @param {number} [init.maxPacketLifeTime] Or tries for so many milliseconds
   * @param {string} [init.protocol]
   * @param {boolean} [init.negotiated] Both ends make it, with the same `id`,
   *   and there is no `datachannel` event
   * @param {number} [init.id]
   * @param {string} [init.priority] 'very-low', 'low', 'medium' or 'high'
   * @returns {RTCDataChannel}
   */
  createDataChannel(label, init) {}

  /**
   * @param {MediaStreamTrack} [track] Only what is about it
   * @returns {Promise<RTCStatsReport>}
   */
  getStats(track) {}

  /**
   * End it. The other end is told, this one fires nothing.
   */
  close() {}

}

/**
 * Messages: strings and bytes.
 *
 * Events: `open`, `message`, `bufferedamountlow`, `closing`, `close`, and
 * `error`, whose `error` is an RTCError. Each has its `on` attribute.
 */
class RTCDataChannel extends EventTarget {

  /**
   * @readonly
   * @type {string}
   */
  label;

  /**
   * @readonly
   * @type {string}
   */
  protocol;

  /**
   * Null until it is known, once there is a connection.
   * @readonly
   * @type {number|null}
   */
  id;

  /**
   * @readonly
   * @type {boolean}
   */
  ordered;

  /**
   * @readonly
   * @type {number|null}
   */
  maxRetransmits;

  /**
   * @readonly
   * @type {number|null}
   */
  maxPacketLifeTime;

  /**
   * @readonly
   * @type {boolean}
   */
  negotiated;

  /**
   * @readonly
   * @type {string}
   */
  priority;

  /**
   * 'connecting', 'open', 'closing' or 'closed'.
   * @readonly
   * @type {string}
   */
  readyState;

  /**
   * The bytes given to `send()` that have not left yet.
   * @readonly
   * @type {number}
   */
  bufferedAmount;

  /**
   * `bufferedamountlow` is fired when `bufferedAmount` falls to it. Default 0.
   * @type {number}
   */
  bufferedAmountLowThreshold;

  /**
   * What bytes arrive as: 'arraybuffer' (the default) or 'blob'.
   * @type {string}
   */
  binaryType;

  /**
   * An InvalidStateError when it is not open, a TypeError for more than
   * `pc.sctp.maxMessageSize` bytes (256 KB between two bro apps), and an
   * OperationError when more than 16 MB would wait. A Blob is read first; what
   * is sent after it arrives after it.
   * @param {(string|ArrayBuffer|ArrayBufferView|Blob)} data
   */
  send(data) {}

  /**
   * What was sent still arrives.
   */
  close() {}

}

/**
 * What sends one track.
 */
class RTCRtpSender {

  /**
   * @readonly
   * @type {MediaStreamTrack|null}
   */
  track;

  /**
   * @readonly
   * @type {RTCDtlsTransport|null}
   */
  transport;

  /**
   * @param {string} kind 'audio' or 'video'
   * @returns {{codecs: Object[], headerExtensions: Object[]}|null}
   */
  static getCapabilities(kind) {}

  /**
   * `encodings` has one entry: `active`; `maxBitrate` in bits a second (left
   * out: 2.5 million for pictures); and for pictures `scaleResolutionDownBy`,
   * 1 or more.
   * @returns {Object} transactionId, encodings, codecs, headerExtensions, rtcp
   */
  getParameters() {}

  /**
   * Change the encodings.
   * @param {Object} parameters What `getParameters()` just gave, changed. An
   *   InvalidModificationError for any other.
   * @returns {Promise<void>}
   */
  setParameters(parameters) {}

  /**
   * Send another track of the same kind, or none, without negotiating.
   * @param {MediaStreamTrack|null} track
   * @returns {Promise<void>}
   */
  replaceTrack(track) {}

  /**
   * @param {...MediaStream} streams
   */
  setStreams(...streams) {}

  /**
   * @returns {Promise<RTCStatsReport>}
   */
  getStats() {}

}

/**
 * What receives one track.
 */
class RTCRtpReceiver {

  /**
   * There from the start, and `muted` until something arrives.
   * @readonly
   * @type {MediaStreamTrack}
   */
  track;

  /**
   * @readonly
   * @type {RTCDtlsTransport|null}
   */
  transport;

  /**
   * @param {string} kind 'audio' or 'video'
   * @returns {{codecs: Object[], headerExtensions: Object[]}|null}
   */
  static getCapabilities(kind) {}

  /**
   * @returns {Object} codecs, headerExtensions, rtcp
   */
  getParameters() {}

  /**
   * @returns {Promise<RTCStatsReport>}
   */
  getStats() {}

}

/**
 * A sender and a receiver that share a section of the descriptions.
 */
class RTCRtpTransceiver {

  /**
   * @readonly
   * @type {string|null}
   */
  mid;

  /**
   * @readonly
   * @type {RTCRtpSender}
   */
  sender;

  /**
   * @readonly
   * @type {RTCRtpReceiver}
   */
  receiver;

  /**
   * What is wanted: 'sendrecv', 'sendonly', 'recvonly' or 'inactive'. Reads
   * 'stopped' after `stop()`.
   * @type {string}
   */
  direction;

  /**
   * What was agreed last.
   * @readonly
   * @type {string|null}
   */
  currentDirection;

  /**
   * @param {Object[]} codecs Of `getCapabilities()`, the best first; none for
   *   all, as they are. InvalidModificationError for another codec.
   */
  setCodecPreferences(codecs) {}

  /**
   * End both, for good.
   */
  stop() {}

}

/**
 * What `getStats()` gives: a read-only Map of objects by their `id`, each with
 * a `type` and a `timestamp`. The types: 'peer-connection', 'transport',
 * 'candidate-pair', 'local-candidate', 'remote-candidate', 'data-channel',
 * 'codec', 'inbound-rtp', 'outbound-rtp' and 'remote-inbound-rtp'.
 */
class RTCStatsReport {

  /**
   * @readonly
   * @type {number}
   */
  size;

  /**
   * @param {string} id
   * @returns {Object|undefined}
   */
  get(id) {}

  /**
   * @param {string} id
   * @returns {boolean}
   */
  has(id) {}

  keys() {}

  values() {}

  entries() {}

  /**
   * @param {function(Object, string, RTCStatsReport): void} fn
   */
  forEach(fn) {}

}
