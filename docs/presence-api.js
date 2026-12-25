/**
 * =============================================================================
 * Wake lock, idle user, badge, orientation, permissions - the app and its desktop
 * =============================================================================
 *
 * navigator.wakeLock keeps the display on, IdleDetector says when nobody is at
 * the machine, navigator.setAppBadge puts a count on the app's taskbar button,
 * screen.orientation says which way the display stands, and
 * navigator.permissions what the app was granted.
 *
 * Where each is:
 *   - Wake lock: Windows, macOS and Wayland. (A fullscreen window keeps its
 *     display on without one.)
 *   - IdleDetector: Windows and macOS. Elsewhere start() is refused with a
 *     NotSupportedError.
 *   - Badge: Windows (over the taskbar button) and macOS (the Dock icon).
 *     Elsewhere the two functions are not there.
 *
 * Headless: a wake lock is granted and nothing is kept on; the badge is kept but
 * not shown; the user is what `__host.setUserIdle(ms, locked)` says.
 *
 * @example
 *   // --- Keep the display on while a recipe is open ---------------------------
 *   let lock = await navigator.wakeLock.request('screen');
 *   document.addEventListener('visibilitychange', async () => {
 *     // It was released as the window was minimized.
 *     if (document.visibilityState === 'visible') lock = await navigator.wakeLock.request('screen');
 *   });
 *
 * @example
 *   // --- Away after five minutes ----------------------------------------------
 *   const idle = new IdleDetector();
 *   idle.onchange = () => setAway(idle.userState === 'idle' || idle.screenState === 'locked');
 *   await idle.start({ threshold: 300000 });
 *
 * @example
 *   if (navigator.setAppBadge) navigator.setAppBadge(unread);   // 0 takes it away
 */

/**
 * `navigator.wakeLock`, in documents.
 */
class WakeLock {

  /**
   * Rejects with a NotAllowedError while the page is hidden, and where the
   * desktop does not let a window keep the display on.
   * @param {string} [type]  'screen', the only one.
   * @returns {Promise<WakeLockSentinel>}
   */
  request(type) {}

}

/**
 * One wake lock. Events: `release`, by release() or as the page is hidden. The
 * display is let go with the last of them.
 */
class WakeLockSentinel {

  /**
   * @readonly
   * @type {boolean}
   */
  released;

  /**
   * 'screen'.
   * @readonly
   * @type {string}
   */
  type;

  /**
   * @returns {Promise<void>}
   */
  release() {}

  /**
   * @type {EventHandler}
   */
  onrelease;

}

/**
 * Whether the user is at the machine, in any app. Looked at once a second.
 * Events: `change`.
 */
class IdleDetector {

  constructor() {}

  /**
   * An app needs no leave of its user for this.
   * @returns {Promise<string>} 'granted'
   */
  static requestPermission() {}

  /**
   * 'active' or 'idle'; null until started.
   * @readonly
   * @type {string|null}
   */
  userState;

  /**
   * 'locked' or 'unlocked'; null until started.
   * @readonly
   * @type {string|null}
   */
  screenState;

  /**
   * @param {{threshold?: number, signal?: AbortSignal}} [options]
   *   threshold: ms without input that make the user idle, at least 60000 (the
   *   default). signal: stops it.
   * @returns {Promise<void>}
   */
  start(options) {}

  /**
   * @type {EventHandler}
   */
  onchange;

}

/**
 * Show a count on the app's icon, in documents and workers. The app has one
 * badge, whoever sets it.
 * @param {number} [count]  0 takes the badge away; left out, a dot. Windows
 *   shows more than 99 as 99+.
 * @returns {Promise<void>}
 */
navigator.setAppBadge = function(count) {};

/**
 * Take the badge away.
 * @returns {Promise<void>}
 */
navigator.clearAppBadge = function() {};

/**
 * `screen.orientation`, in documents: the display the window is on. Events:
 * `change`.
 */
class ScreenOrientation {

  /**
   * 'landscape-primary' or 'portrait-primary'.
   * @readonly
   * @type {string}
   */
  type;

  /**
   * 0, or 90 for portrait.
   * @readonly
   * @type {number}
   */
  angle;

  /**
   * Rejects with a NotSupportedError: the display is the user's to turn.
   * @param {string} orientation
   * @returns {Promise<void>}
   */
  lock(orientation) {}

  /**
   * Nothing: there is never a lock.
   */
  unlock() {}

  /**
   * @type {EventHandler}
   */
  onchange;

}

/**
 * `navigator.permissions`, in documents and workers. It asks the user nothing:
 * `bro.app.requestPermission` does, or the first use.
 */
class Permissions {

  /**
   * Of the app's capabilities (docs/apps.md): 'camera', 'microphone' (`mic`),
   * 'midi', 'bluetooth' and 'display-capture' (`screen`). Always granted:
   * 'notifications', 'persistent-storage', 'screen-wake-lock',
   * 'idle-detection', 'clipboard-read' and 'clipboard-write'. Any other name
   * rejects with a TypeError.
   * @param {{name: string}} descriptor
   * @returns {Promise<PermissionStatus>}
   */
  query(descriptor) {}

}

/**
 * Events: `change`, as the grant is given or taken back.
 */
class PermissionStatus {

  /**
   * @readonly
   * @type {string}
   */
  name;

  /**
   * 'granted', 'denied' (the manifest does not declare it, or the user said no)
   * or 'prompt' (declared, not decided).
   * @readonly
   * @type {string}
   */
  state;

  /**
   * @type {EventHandler}
   */
  onchange;

}
