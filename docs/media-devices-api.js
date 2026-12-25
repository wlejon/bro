/**
 * =============================================================================
 * Media Devices API Reference - navigator.mediaDevices, getUserMedia, setSinkId
 * =============================================================================
 *
 * The machine's microphones and outputs: which there are, any number of
 * microphones open at once, each cleaned for a call if wanted, and where the
 * page's sound goes.
 *
 * A microphone is open from getUserMedia until its last live track is stopped,
 * whether anything listens to it or not; then its device is let go. It needs
 * the `mic` permission. The list of devices, with their names, does not.
 *
 * ECHO, NOISE, LOUDNESS
 *   - echoCancellation takes out what the speakers play, whichever program plays
 *     it. The delay from speaker to microphone (up to half a second) and the
 *     room are found by themselves, in a second or two of sound, and followed
 *     as they change; both sides can speak at once. macOS does it with the
 *     system's own canceller. Linux needs PipeWire.
 *   - noiseSuppression takes the room's steady noise (fans, hum, hiss) down by
 *     20 dB. It also takes out mains hum, wind, feedback, the clicks of keys and
 *     the late echo of a room. A voice in the next room stays, and a tone held
 *     for longer than a moment goes: for music, turn it off.
 *   - autoGainControl brings speech to one loudness, and only speech moves it.
 *   All three are on unless told otherwise. They cost 27 ms of delay with echo
 *   cancellation, 11 ms without it. With all three off the sound is the
 *   device's, past the system's own processing: for music, or hearing oneself.
 *
 * Headless there are no devices, until audioDevices() makes some
 * (docs/headless.md).
 */

// ---- the list ---------------------------------------------------------------

/**
 * Every microphone and output, the default first of each kind.
 * `deviceId` is the same the next time, and the one bro.mic.devices() has.
 * There are no groups: groupId is ''. Cameras are bro.camera's.
 * @returns {Promise<Array<MediaDeviceInfo>>} {deviceId, kind: 'audioinput' | 'audiooutput', label, groupId}
 */
navigator.mediaDevices.enumerateDevices = function() {};

// Something was plugged in or out, or another device is the default. It comes
// within half a second.
navigator.mediaDevices.addEventListener('devicechange', async () => {
    const all = await navigator.mediaDevices.enumerateDevices();
    showMicrophones(all.filter((d) => d.kind === 'audioinput'));
});

/** The constraints below, each true. */
navigator.mediaDevices.getSupportedConstraints = function() {};

// ---- a microphone -----------------------------------------------------------

/**
 * Opens a microphone. A bare value is a wish; {exact}, {min} and {max} are not:
 * what cannot be met rejects with an OverconstrainedError naming it in
 * `constraint`.
 *
 * Rejects with NotAllowedError (no permission), NotFoundError (no microphone,
 * or `video` was asked for), NotReadableError (the device does not open),
 * TypeError (neither audio nor video).
 *
 * @param {Object} constraints
 * @param {boolean|Object} constraints.audio true, or
 *   {string} deviceId            '' and 'default' follow the system's default as it changes; any
 *                                other is that device, and the track ends when it is unplugged
 *   {boolean} echoCancellation, noiseSuppression, autoGainControl   true
 *   {number} channelCount        1; 2 are the same sound twice unless all three above are off
 *   {number} sampleRate          48000; 8000 to 192000
 * @returns {Promise<MediaStream>} docs/media-recorder-api.js: play it, record it, send it, put it in a graph
 */
navigator.mediaDevices.getUserMedia = function(constraints) {};

// Two at once, one of them as it is:
const voice = await navigator.mediaDevices.getUserMedia({ audio: { deviceId: { exact: headsetId } } });
const guitar = await navigator.mediaDevices.getUserMedia({ audio: {
    deviceId: { exact: interfaceId }, channelCount: 2,
    echoCancellation: false, noiseSuppression: false, autoGainControl: false,
} });

const track = voice.getAudioTracks()[0];
// What it is now: the three switches, channelCount, sampleRate, latency in
// seconds, and as deviceId the device that is heard, also where the default is followed.
track.getSettings();
track.getCapabilities();      // {echoCancellation: [true, false], sampleRate: {min, max}, ...}
// The switches change while it runs, for its clones as well. An open microphone
// keeps its device, rate and channels: another one `exact` rejects.
await track.applyConstraints({ echoCancellation: false });
// 'mute' while the default is gone, 'unmute' when there is one again, 'ended'
// when the device chosen is unplugged or the permission is taken back.
track.onended = () => tell('The microphone was unplugged.');
track.stop();

/**
 * How loud a microphone is, without opening a track: for a list where each
 * shows whether it hears something. The first call begins to listen, and
 * listening ends two seconds after the last. Needs `mic`.
 * @param {string} [deviceId] the default without it
 * @returns {{rms: number, peak: number}|null} rms of the last tenth of a second, the largest sample since
 *   the last call; null while the device is not open
 */
bro.audio.inputLevel = function(deviceId) {};

// ---- outputs ----------------------------------------------------------------

/**
 * Where the page's audio goes: an audiooutput's deviceId, or '' for the
 * system's default, followed as it changes. Every AudioContext plays into one
 * mix, so this moves all of them, and all that plays beside them. Echo
 * cancellation follows. Rejects with NotFoundError for a device that is not there.
 * `sinkId` says where it goes, and onsinkchange is called after a change made here.
 * @param {string} deviceId
 * @returns {Promise<void>}
 */
AudioContext.prototype.setSinkId = function(deviceId) {};

/**
 * One <audio> or <video> on an output of its own; '' puts it back with the
 * rest. Some 25 ms later than without. An element in an audio graph is heard
 * where the graph is.
 * @param {string} deviceId
 * @returns {Promise<void>}
 */
HTMLMediaElement.prototype.setSinkId = function(deviceId) {};

// The ringtone on the speakers while the call is in the headset:
await ringtone.setSinkId(speakersId);
await new AudioContext().setSinkId(headsetId);
