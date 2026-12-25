/**
 * =============================================================================
 * Media Session API Reference - navigator.mediaSession, MediaMetadata
 * =============================================================================
 *
 * What plays, shown by the desktop, and its media keys. An <audio> or <video>
 * that plays needs nothing: it is shown under the page's title, and play,
 * pause and seeking act on it. A page adds what it plays, and handlers for what
 * it does itself (the next track).
 *
 * WHERE IT SHOWS
 *   - macOS: Now Playing in Control Center and on the lock screen, the media
 *     keys, and the buttons of headphones.
 *   - Windows: the media controls beside the volume and on the lock screen,
 *     and the media keys.
 *   - Linux: the desktop's media controls and keys, and playerctl, as an MPRIS
 *     player named after the app.
 *   - Headless: nowPlaying() and mediaCommand() (docs/headless.md).
 *
 * WHICH ELEMENT: the one that plays, unless it is muted or shorter than five
 * seconds (an effect). The one shown stays until another plays and it does not.
 * Paused, it stays shown. A frame's or an appview's page has the API, and what
 * it says is not shown.
 */

// ---- what plays -------------------------------------------------------------
navigator.mediaSession.metadata = new MediaMetadata({
    title: 'Undertow',
    artist: 'Night Ferry',
    album: 'Tides',
    // The largest by `sizes` is shown: a file of the app, a blob:, data: or
    // http(s) URL.
    artwork: [{ src: 'covers/tides.png', sizes: '512x512', type: 'image/png' }],
});
// title, artist, album and artwork can be set later, on the same object.
navigator.mediaSession.metadata.title = 'Undertow (live)';

// ---- the keys and buttons ---------------------------------------------------
// 'play', 'pause', 'stop', 'previoustrack', 'nexttrack', 'seekbackward',
// 'seekforward' and 'seekto' come from the desktop; a button is there when it
// has a handler or the element answers it. The other actions of the standard
// are taken and never come. An unknown name throws a TypeError. null removes.
navigator.mediaSession.setActionHandler('nexttrack', () => playNext());
navigator.mediaSession.setActionHandler('seekto', (d) => { audio.currentTime = d.seekTime; });
// seekbackward / seekforward: d.seekOffset in seconds when the desktop says how far.
navigator.mediaSession.setActionHandler('seekforward', (d) => { audio.currentTime += d.seekOffset ?? 10; });
// With a handler the element is left alone: the handler does it all. Without
// one, play, pause, stop (a pause), seekto and the ten second skips act on it.

// ---- where it is ------------------------------------------------------------
// The element's own position and length are used unless the page says others.
navigator.mediaSession.setPositionState({ duration: 200, position: 50, playbackRate: 1 });
navigator.mediaSession.setPositionState();  // the element's again

// ---- sound with no element --------------------------------------------------
// 'none' (as it starts), 'paused' or 'playing'. An app whose sound is Web Audio
// or bro.audio says 'playing' to be shown and to get the keys, 'none' to stop.
navigator.mediaSession.playbackState = 'playing';
