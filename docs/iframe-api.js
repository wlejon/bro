/**
 * =============================================================================
 * HTMLIFrameElement (<iframe>) - Embedded Isolated Sub-Documents
 * =============================================================================
 *
 * Implements the HTMLIFrameElement interface for embedding isolated bro app
 * sub-documents with independent JS realms, DOM trees, CSS cascades, timers,
 * and GPU surfaces.
 *
 * A frame is a realm of its own (its own globals, builtins frozen as the
 * page's are), and it is the page's own app: the page reaches its window and
 * document and the frame reaches `parent`, `top` and `frameElement`, as the
 * web's same-origin frames do, and a function of either runs in its own realm
 * whoever calls it. Another app running inline is an `<appview>`
 * (docs/appview-api.js), reached only by message.
 *
 * The sub-document's `<script>` tags run in document order as the main
 * document's do, `<script type="module">` included: inline and `src=` modules
 * resolve their relative imports against the sub-document's folder, and a
 * module may use top-level `await`.
 *
 * `srcdoc` is the page's markup itself, and is shown instead of `src`. Its URL
 * is `about:srcdoc`, and relative URLs in it are those of the page the frame is
 * in. A frame with neither, or with `src="about:blank"`, has an empty page the
 * parent may write to. `load` fires at the element in every case, and before
 * the window's own `load` for a frame the page's markup holds.
 *
 * Its canvases have every context the page's have, `webgl`, `webgpu`, `scene`
 * and `kernel` included. They go with the frame: a WebGL object the page still
 * holds then answers as one of a lost context.
 *
 * A frame may hold frames, and so may a window opened with `bro.window.open`.
 * A page is not loaded inside itself, and an `<appview>` inside an `<appview>`
 * does not run. A frame inside an `<appview>` runs with that app's permissions.
 *
 * A `src` that is a .pdf shows the document, scrolled and with its text to
 * select, at the page `#page=3` names (docs/pdf-read-api.js). A `src` that is
 * an image file (or a `data:image/...` URL) shows the image.
 *
 * An `<embed src>` or `<object data>` shows the same things in a frame of its
 * own: a page (.html, .xhtml, .svg, .xml, or a folder ending in `/`), a .pdf, an
 * image, or a blob: URL of one. It is 300 by 150 CSS px, or the size of the
 * image, unless its width and height say otherwise. An `<object>` whose data
 * cannot be shown (a missing file, a type bro has no viewer for) shows its
 * children instead, and an `<embed>` or `<object>` in one that is shown loads
 * nothing. `load` fires on the element once it shows; a missing file is an
 * `error` event on an `<object>`. Setting the attribute again loads the new
 * source.
 *
 * A `src` folder outside the app's own folders is read as `fs` would read it
 * (docs/apps.md, Permissions): without `files` it is refused (logged) and no
 * sub-document loads. The same holds for the page's other subresources from
 * disk: an `<img>` or CSS url() (the `error` event), a `<video>` (a failed
 * load), an `@font-face` src or an `@import`. They are answered from what is
 * decided and never raise a prompt.
 *
 * @example
 *   // Create dynamic iframe and capture its rendered output
 *   const frame = document.createElement('iframe');
 *   frame.src = './embedded_app/';
 *   frame.addEventListener('load', () => {
 *     const image = frame.capture();
 *     console.log('Captured frame dimensions:', image.width, image.height);
 *   });
 *   document.body.appendChild(frame);
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * Embedded sub-document element interface.
 */
class HTMLIFrameElement extends HTMLElement {

  /**
   *  Source path or directory for embedded sub-document.
   * @type {string}
   */
  src;

  /**
   *  The markup of the page it shows, instead of `src`.
   * @type {string}
   */
  srcdoc;

  /**
   *  Intrinsic width of iframe element.
   * @type {string}
   */
  width;

  /**
   *  Intrinsic height of iframe element.
   * @type {string}
   */
  height;

  /**
   *  Document of the page it shows, loading it now if it has not; null while
   *  the element is outside a document.
   * @readonly
   * @type {*}
   */
  contentDocument;

  /**
   *  Window of the page it shows, loading it now if it has not; null while the
   *  element is outside a document.
   * @readonly
   * @type {*}
   */
  contentWindow;

  /**
   *  The document of an SVG image it shows, else null.
   * @returns {Document|null}
   */
  getSVGDocument() {}

  /**
   *  Rebuilds and reloads sub-document from its current src.
   */
  reload() {}

  /**
   *  Synchronously captures rendered pixels of sub-document as an ImageData.
   * @returns {Object|null}
   */
  capture() {}

}

/**
 * An <embed>: what `src` names, shown in place.
 */
class HTMLEmbedElement extends HTMLElement {

  /**
   *  What it shows, read back as a whole URL.
   * @type {string}
   */
  src;

  /**
   *  The type of what it shows; one bro has no viewer for shows nothing.
   * @type {string}
   */
  type;

  /**
   *  The document of an SVG image it shows, else null.
   * @returns {Document|null}
   */
  getSVGDocument() {}

}

/**
 * An <object>: what `data` names, shown in place, or its children.
 */
class HTMLObjectElement extends HTMLElement {

  /**
   *  What it shows, read back as a whole URL.
   * @type {string}
   */
  data;

  /**
   *  The type of what it shows; one bro has no viewer for shows its children.
   * @type {string}
   */
  type;

  /**
   *  The document it shows; null for an image, for its children, and before it
   *  has loaded.
   * @readonly
   * @type {Document|null}
   */
  contentDocument;

  /**
   *  The window of that document, or null.
   * @readonly
   * @type {*}
   */
  contentWindow;

  /**
   *  The document of an SVG image it shows, else null.
   * @returns {Document|null}
   */
  getSVGDocument() {}

}

