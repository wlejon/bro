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
 *   - ICE over UDP, with STUN servers over UDP and TURN servers over UDP, TCP
 *     (`?transport=tcp`) and TLS (`turns:`). An end that no longer agrees to
 *     be sent to is not sent to.
 *   - a call goes on when this machine changes to another network: the other
 *     end follows within about two seconds where it can be reached from there.
 *     The new addresses come as `icecandidate` events, as at the beginning, so
 *     that candidates should be passed on for as long as the call lasts.
 *     Without any network the state is 'disconnected' at once. Where neither
 *     end can reach the other's old address, call `restartIce()`.
 *   - data channels, reliable or not, with priorities
 *   - sound as Opus, pictures as VP8 or VP9, each in several encodings
 *     (simulcast) or in layers (`scalabilityMode`). Lost packets are sent
 *     again (RTX) or worked out from others (FlexFEC, and RED and Opus's own
 *     correction for sound). What stays lost is filled in, or a whole picture
 *     asked for.
 *   - pictures as H.264 too (packetization-mode 1; baseline and main), where
 *     the GPU or the system decodes it; sent where the system also has an
 *     encoder, as constrained baseline and without layers. AV1 is received
 *     and not sent. `getCapabilities()` says which there are.
 *   - a rate that follows the network, by when each packet arrived at the
 *     other end and by what was lost. Pictures get smaller, and encodings and
 *     layers are left out, where it is low.
 *   - Sound waits as long as the network is uneven and is stretched or
 *     shortened by whole periods of the voice to get there; pictures wait for
 *     the sound of the same stream, and it for them.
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
 * Another peer may take the call over: an answer or offer whose certificate is
 * another, with new ICE credentials, starts the transport anew. Open data
 * channels close then, and those not yet open are for the new peer. Another
 * certificate without new credentials is an InvalidAccessError.
 *
 * Differs from browsers: new ICE servers given to `setConfiguration()` are for
 * the transports made after it. Not in a build without the `net` pack. Pages
 * only: a Worker has just what an RTCRtpScriptTransform brings it.
 *
 * Not described below, as they are the web's: RTCSessionDescription,
 * RTCIceCandidate, RTCCertificate, RTCError, RTCErrorEvent, RTCTrackEvent,
 * RTCDataChannelEvent, RTCPeerConnectionIceEvent, RTCDTMFToneChangeEvent and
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
   *   `stun:host:port`, `turn:host:port`, `turn:host:port?transport=tcp` and
   *   `turns:host:port`; `stuns:` is taken and not used. A SyntaxError for
   *   another URL, an InvalidAccessError for a TURN server without username
   *   and credential.
   * @param {string} [configuration.iceTransportPolicy] 'all', or 'relay': only through TURN
   * @param {string} [configuration.bundlePolicy] 'balanced', 'max-compat' or 'max-bundle'
   * @param {RTCCertificate[]} [configuration.certificates] Left out: a new one
   */
  constructor(configuration) {}

  /**
   * @param {Object} algorithm `{ name: 'ECDSA', namedCurve: 'P-256' }`, or
   *   `{ name: 'RSASSA-PKCS1-v1_5', hash: 'SHA-256', modulusLength: 2048,
   *   publicExponent: new Uint8Array([1, 0, 1]) }` with 2048 to 8192 bits;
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
   * maxChannels (null until it is connected). There from the first local
   * description with data channels on, null before.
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
   * The next offer looks for a way anew: `negotiationneeded` follows, unless
   * nothing was negotiated yet.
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
   * Null until it is known: when `pc.sctp` is connected.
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
   * The keys of a telephone; null for a sender of pictures.
   * @readonly
   * @type {RTCDTMFSender|null}
   */
  dtmf;

  /**
   * @type {RTCRtpScriptTransform|null}
   */
  transform;

  /**
   * What can be sent: without the codecs that are only received.
   * @param {string} kind 'audio' or 'video'
   * @returns {{codecs: Object[], headerExtensions: Object[]}|null}
   */
  static getCapabilities(kind) {}

  /**
   * `encodings` has an entry for each of `sendEncodings`, one if there were
   * none; sound has one, pictures up to four. An offer that asks for several
   * (`a=simulcast:recv`, as a server's may) makes several of the one that
   * `addTrack` made, each half as wide as the next. Those the other end does
   * not take are gone once an answer is applied. Each has `rid` (of several),
   * `active`, `maxBitrate` in bits a second, `priority` and `networkPriority`
   * ('very-low', 'low', 'medium' or 'high') and `codec`. For pictures also
   * `scaleResolutionDownBy` (1 or more), `maxFramerate` and `scalabilityMode`
   * ('L1T1' to 'L3T3': sizes and rates of pictures in one encoding; several
   * sizes only with VP9; H.264 is sent as 'L1T1' whatever is asked for).
   * @returns {Object} transactionId, encodings, codecs, headerExtensions, rtcp
   */
  getParameters() {}

  /**
   * Change the encodings, without negotiating.
   * @param {Object} parameters What `getParameters()` gave in the same task,
   *   its `encodings` changed. An InvalidStateError without that call, an
   *   InvalidModificationError when anything else, a `rid` or the number of
   *   encodings has changed.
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
   * The streams the other end is told the track belongs to, from the next
   * negotiation on.
   * @param {...MediaStream} streams
   */
  setStreams(...streams) {}

  /**
   * @returns {Promise<RTCStatsReport>}
   */
  getStats() {}

}

/**
 * Sends the tones of a telephone's keys beside the sound (RFC 4733).
 *
 * Events: `tonechange`, whose `tone` is the one that begins, or '' after the
 * last. It has its `on` attribute.
 */
class RTCDTMFSender extends EventTarget {

  /**
   * Whether tones can be sent now: connected, sending a live track, and the
   * other end takes them.
   * @readonly
   * @type {boolean}
   */
  canInsertDTMF;

  /**
   * Those still to come.
   * @readonly
   * @type {string}
   */
  toneBuffer;

  /**
   * In the place of those still to come.
   * @param {string} tones 0 to 9, A to D, `*`, `#`, and `,` for a pause of two
   *   seconds. InvalidCharacterError for another, InvalidStateError when
   *   `canInsertDTMF` is false.
   * @param {number} [duration] Milliseconds of each, 40 to 6000. Default 100
   * @param {number} [interToneGap] Between them, 30 or more. Default 70
   */
  insertDTMF(tones, duration, interToneGap) {}

}

/**
 * Has a Worker see each encoded frame of a sender, before it is sent, or of a
 * receiver, before it is decoded, and change it: end-to-end encryption, or
 * data of one's own beside the picture. The `transform` of an RTCRtpSender or
 * RTCRtpReceiver; null there takes it away. One belongs to the first sender or
 * receiver it is given to, and any other throws an InvalidStateError.
 *
 * The Worker gets the event `rtctransform` (`onrtctransform`), whose
 * `transformer` has:
 *   readable, writable     streams of RTCEncodedVideoFrame or
 *                          RTCEncodedAudioFrame. A frame is written once, in
 *                          the order they came; one that is not is left out,
 *                          and a new key frame follows where that is needed
 *   options                what the constructor was given
 *   generateKeyFrame(rid)  of a video sender: a promise, resolved just before
 *                          the key frame can be read
 *   sendKeyFrameRequest()  of a video receiver
 *
 * A frame has `data`, an ArrayBuffer that can be written into or replaced,
 * `getMetadata()`, and of a picture `type`, 'key' or 'delta'. The metadata has
 * no audioLevel and no senderCaptureTimeOffset. Frames can be cloned and
 * posted; a copy cannot be written to the transformer.
 *
 * @example
 *   // page
 *   sender.transform = new RTCRtpScriptTransform(worker, { side: 'send' });
 *   // worker
 *   onrtctransform = ({ transformer: { readable, writable } }) => {
 *     readable.pipeThrough(new TransformStream({
 *       transform(frame, controller) {
 *         const bytes = new Uint8Array(frame.data);
 *         for (let i = 10; i < bytes.length; i++) bytes[i] ^= 0x5a;
 *         controller.enqueue(frame);
 *       },
 *     })).pipeTo(writable);
 *   };
 */
class RTCRtpScriptTransform {

  /**
   * @param {Worker} worker
   * @param {*} [options]  cloned
   * @param {Object[]} [transfer]  of what is in it
   */
  constructor(worker, options, transfer) {}
}

/**
 * What receives one track.
 */
class RTCRtpReceiver {

  /**
   * @type {RTCRtpScriptTransform|null}
   */
  transform;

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
   * How long to hold back what arrives, at least, in milliseconds from 0 to
   * 4000; null for as long as the network needs. More than 800 ms beyond that
   * is not held for sound.
   * @type {number|null}
   */
  jitterBufferTarget;

  /**
   * @returns {Object} codecs, headerExtensions, rtcp
   */
  getParameters() {}

  /**
   * Who was heard or seen in the last ten seconds, the newest first.
   * @returns {Array<{source: number, timestamp: number, rtpTimestamp: number, audioLevel: (number|undefined)}>}
   */
  getSynchronizationSources() {}

  /**
   * The same of those a mixer between the ends names.
   * @returns {Array<{source: number, timestamp: number, rtpTimestamp: number, audioLevel: (number|undefined)}>}
   */
  getContributingSources() {}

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
   * @returns {Array<{uri: string, direction: string}>} What the next offer has
   */
  getHeaderExtensionsToNegotiate() {}

  /**
   * @param {Array<{uri: string, direction: string}>} extensions What
   *   `getHeaderExtensionsToNegotiate()` gave, with other directions; 'stopped'
   *   leaves one out. That of the mid has to stay. An InvalidModificationError
   *   for another list.
   */
  setHeaderExtensionsToNegotiate(extensions) {}

  /**
   * @returns {Array<{uri: string, direction: string}>} What was agreed;
   *   'stopped' for one that was not
   */
  getNegotiatedHeaderExtensions() {}

  /**
   * End both, for good.
   */
  stop() {}

}

/**
 * What the packets are encrypted by. Those that share a transport share the object.
 *
 * Events: `statechange` and `error`, each with its `on` attribute.
 */
class RTCDtlsTransport extends EventTarget {

  /**
   * @readonly
   * @type {RTCIceTransport}
   */
  iceTransport;

  /**
   * 'new', 'connecting', 'connected', 'failed' or 'closed'.
   * @readonly
   * @type {string}
   */
  state;

  /**
   * @returns {ArrayBuffer[]} DER; none before it is connected
   */
  getRemoteCertificates() {}

}

/**
 * The way to the other end.
 *
 * Events: `statechange`, `gatheringstatechange` and
 * `selectedcandidatepairchange`, each with its `on` attribute.
 */
class RTCIceTransport extends EventTarget {

  /**
   * 'unknown', 'controlling' or 'controlled'.
   * @readonly
   * @type {string}
   */
  role;

  /**
   * Always 'rtp'.
   * @readonly
   * @type {string}
   */
  component;

  /**
   * As `pc.iceConnectionState`, of this one.
   * @readonly
   * @type {string}
   */
  state;

  /**
   * 'new', 'gathering' or 'complete'.
   * @readonly
   * @type {string}
   */
  gatheringState;

  /**
   * @returns {RTCIceCandidate[]}
   */
  getLocalCandidates() {}

  /**
   * @returns {RTCIceCandidate[]}
   */
  getRemoteCandidates() {}

  /**
   * @returns {{local: RTCIceCandidate, remote: RTCIceCandidate}|null} What is used
   */
  getSelectedCandidatePair() {}

  /**
   * @returns {{usernameFragment: string, password: string}|null}
   */
  getLocalParameters() {}

  /**
   * @returns {{usernameFragment: string, password: string}|null}
   */
  getRemoteParameters() {}

}

/**
 * What `getStats()` gives: a read-only Map of objects by their `id`, each with
 * a `type` and a `timestamp`. The types: 'peer-connection', 'transport',
 * 'candidate-pair', 'local-candidate', 'remote-candidate', 'data-channel',
 * 'codec', 'certificate', 'media-source' (a track that is sent),
 * 'inbound-rtp', 'outbound-rtp' (one for each encoding), and what the other
 * end reports of the two: 'remote-outbound-rtp' and 'remote-inbound-rtp'.
 * 'media-playout' is of received sound that an element plays: how long it
 * takes from there to the speakers (`totalPlayoutDelay`, over all samples), and
 * the silence where they had to wait (`synthesizedSamplesDuration`). A
 * member whose name ends in `Id` is the `id` of another. The `address` of a
 * remote candidate that signalling did not bring is null.
 * `selectedCandidatePairChanges` of the transport counts the ways taken.
 * Of a call over a bad network these say the most:
 * `availableOutgoingBitrate` of the pair; `targetBitrate`,
 * `retransmittedPacketsSent`, `fecPacketsSent`, `qualityLimitationReason` and
 * `totalPacketSendDelay` of what is sent; `packetsLost`, `jitter`,
 * `concealedSamples`, `freezeCount`, `totalFreezesDuration` and
 * `jitterBufferDelay` of what is received; `fractionLost` and `roundTripTime`
 * of what the other end reports. An end that sends nothing has its
 * `roundTripTime` in 'remote-outbound-rtp', when the other end answers
 * extended reports (RFC 3611).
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
