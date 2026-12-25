/**
 * SVG: its animation (SMIL) and its DOM
 *
 * An <svg> in a page is part of the document: styled by its sheets, found by
 * its selectors, drawn by the same renderer. An SVG file in an <img>, a CSS
 * background or an <image> is drawn from a document of its own, animated too.
 * Opened as a page (bro picture.svg, an <iframe>'s src), it is a document of
 * type image/svg+xml whose scripts run; a root without width and height fills
 * the window.
 * Geometry's types (DOMMatrix, DOMPoint) are in docs/geometry-api.js.
 *
 * ANIMATION: <animate>, <set>, <animateTransform> and <animateMotion> (with a
 *   path, values, from/to/by, or an <mpath>), on an attribute or a CSS property.
 *   - begin and end are lists of offsets ('1.5s', '0:02'), events ('click',
 *     'button.click+0.5s'), other animations' times ('a.begin', 'a.end-1s',
 *     'a.repeat(2)'), accessKey(x) and 'indefinite'. wallclock() is not read.
 *   - dur, repeatCount, repeatDur, min, max, restart, fill, calcMode (discrete,
 *     linear, paced, spline), keyTimes, keySplines, keyPoints, rotate,
 *     additive, accumulate.
 *   - A path's `d` changes shape between paths of the same commands.
 *   - They run on the clock Web Animations and CSS animations run on, so
 *     bro.time pauses and stretches them and headless advanceTime(ms) moves
 *     them exactly. A CSS or script animation of the same property is over them.
 *   - getAttribute and baseVal keep the value without animation; animVal and
 *     getComputedStyle have the animated one.
 *   - Each outermost <svg> has its own time, which starts when it is first
 *     styled. An animated `class` does not restyle.
 *
 * DOM: every attribute with an object in SVG 2 has it, live over the attribute's
 *   text: a change to either is seen in the other. An object from animVal is
 *   read only (NoModificationAllowedError).
 *   - SVGAnimatedLength (`circle.r`), SVGAnimatedNumber, SVGAnimatedInteger,
 *     SVGAnimatedBoolean, SVGAnimatedEnumeration (its constants on the
 *     interface: SVGMarkerElement.SVG_MARKERUNITS_STROKEWIDTH),
 *     SVGAnimatedString (`className`, `href`), SVGAnimatedAngle,
 *     SVGAnimatedRect (`viewBox`), SVGAnimatedPreserveAspectRatio,
 *     SVGAnimatedLengthList (`text.x`), SVGAnimatedNumberList (`text.rotate`),
 *     SVGAnimatedTransformList (`transform`, `gradientTransform`,
 *     `patternTransform`).
 *   - `className` of an SVG element is an SVGAnimatedString, as on the web: use
 *     setAttribute('class', ...) or classList.
 *   - Lists (SVGNumberList, SVGLengthList, SVGPointList, SVGTransformList,
 *     SVGStringList) have length, numberOfItems, [i], getItem, appendItem,
 *     insertItemBefore, replaceItem, removeItem, initialize, clear and
 *     iteration. An item that is in a list already goes into another as a copy.
 *   - An SVG <a> has target (animated), href (animated), download, ping, rel,
 *     relList, hreflang, type, referrerPolicy and the parts of its URL (hash,
 *     host, hostname, origin, password, pathname, port, protocol, search,
 *     username). <script> has type, async, defer, crossOrigin, referrerPolicy;
 *     <style> has type, media, title and sheet, and applies while its type is
 *     CSS; <image> has fetchPriority, referrerPolicy and crossOrigin.
 *   - currentScale and currentTranslate of an outermost <svg> keep what they
 *     are given and draw nothing differently. On a nested one they are 1 and
 *     0 0, and the point is read only.
 *   - Not there: <use>'s instance tree.
 *
 * THE POINTER hits what is drawn, the topmost first: a shape on its fill and
 *   its stroke (caps, joins and dashes with it), text on its characters' cells,
 *   a <use> where what it shows is, a <foreignObject>'s HTML as in a page,
 *   within clip paths and CSS shapes but not masks. `pointer-events` says which
 *   part takes it; `bounding-box` on a group takes all of its box.
 *   An element with a tabindex takes focus where it is drawn: not a gradient,
 *   nor a shape in <defs>, which have no client rects either.
 *
 * @example
 * const c = svg.querySelector('circle');
 * c.r.baseVal.value = 20;                              // r="20"
 * c.cx.baseVal.convertToSpecifiedUnits(SVGLength.SVG_LENGTHTYPE_PERCENTAGE);
 * c.transform.baseVal.appendItem(svg.createSVGTransformFromMatrix(
 *   svg.createSVGMatrix().translate(10, 0).rotate(45)));
 */

// ── Animation ────────────────────────────────────────────────────────────────

const svg = document.querySelector('svg');       // SVGSVGElement
svg.pauseAnimations();                           // this <svg>'s time stands still
svg.unpauseAnimations();
svg.animationsPaused();
svg.getCurrentTime();                            // seconds
svg.setCurrentTime(1.5);                         // animVal and styles follow at once; no
                                                 // events for what was passed over

const anim = svg.querySelector('animate');       // SVGAnimationElement
anim.targetElement;                              // what it animates, or null
anim.beginElement();                             // as an 'indefinite' begin waits for
anim.beginElementAt(0.5);                        // seconds from now
anim.endElement();
anim.endElementAt(0.5);
anim.getStartTime();                             // of the current interval; InvalidStateError without one
anim.getCurrentTime();
anim.getSimpleDuration();                        // NotSupportedError without one
anim.addEventListener('beginEvent', () => {});   // and 'endEvent', 'repeatEvent' (event.detail: which);
anim.onbegin = () => {};                         // onend, onrepeat; attributes of those names too

// ── Values ───────────────────────────────────────────────────────────────────

const length = svg.createSVGLength();            // of no element: em is 16, % is 0
length.valueAsString = '2cm';                    // SyntaxError for no number, length or percentage
length.value;                                    // user units
length.valueInSpecifiedUnits;                    // 2
length.unitType;                                 // SVGLength.SVG_LENGTHTYPE_CM; UNKNOWN for rem, vw, calc()...
length.newValueSpecifiedUnits(SVGLength.SVG_LENGTHTYPE_MM, 5);
length.convertToSpecifiedUnits(SVGLength.SVG_LENGTHTYPE_PX);

const angle = svg.createSVGAngle();              // the same members; value in degrees
marker.setOrientToAngle(angle);
marker.setOrientToAuto();

const t = svg.createSVGTransform();              // type, angle, matrix (live)
t.setTranslate(10, 20);                          // setScale, setRotate(a, cx, cy), setSkewX, setSkewY, setMatrix
shape.transform.baseVal.appendItem(t);
shape.transform.baseVal.consolidate();           // all of it as one matrix
polyline.points[0].x = 5;                        // animatedPoints for the animated ones

svg.viewBox.baseVal.width;
svg.preserveAspectRatio.baseVal.align = SVGPreserveAspectRatio.SVG_PRESERVEASPECTRATIO_NONE;

// ── Geometry ─────────────────────────────────────────────────────────────────

shape.getBBox();                                 // SVGRect: its fill's box in its own units
                                                 // (no stroke, without its own transform);
                                                 // 0 0 0 0 for one with no size or display: none
shape.getBBox({ stroke: true, markers: true });  // with those parts; fill: false leaves the fill out,
                                                 // clipped: true cuts it to the box of its clip path
shape.getCTM(); shape.getScreenCTM();            // SVGMatrix to the outermost <svg>'s viewport, viewBox
                                                 // included, or to client coordinates, with
                                                 // the CSS transforms around it
shape.ownerSVGElement;                           // the nearest <svg> around it, or null (also for an <svg> in
                                                 // a <foreignObject>); viewportElement is the same
// SVGMatrix, SVGPoint and SVGRect are interfaces of their own, as in Chromium:
// shape.getCTM() instanceof DOMMatrix is false. A matrix has a..f, multiply,
// inverse, translate, scale, scaleNonUniform, rotate, rotateFromVector, flipX,
// flipY, skewX and skewY; each answers a new one.
const p = svg.createSVGPoint();
p.x = ev.clientX; p.y = ev.clientY;
const local = p.matrixTransform(shape.getScreenCTM().inverse());
shape.getTotalLength();                          // of every shape, not <path> alone
shape.getPointAtLength(10);                      // SVGPoint
shape.isPointInFill({ x: 5, y: 5 });
shape.isPointInStroke({ x: 5, y: 5 });

// The shapes, text, images and uses in a rectangle of svg's user space, as a
// NodeList: those drawn in some of it, or those whose boxes are all in it. Not
// what is hidden or has pointer-events: none; under the second argument only,
// when it is an element.
const area = svg.createSVGRect();
area.x = 10; area.y = 10; area.width = 100; area.height = 50;
svg.getIntersectionList(area, null);
svg.getEnclosureList(area, null);
svg.checkIntersection(shape, area);              // of a <g>, all of the shapes in it
svg.checkEnclosure(shape, area);
svg.deselectAll();                               // the document's selection

// ── Text (<text>, <tspan>, <textPath>) ───────────────────────────────────────

// A character is a UTF-16 unit of the text as shown, white space collapsed. A
// number that is none's is an IndexSizeError.
text.getNumberOfChars();
text.getComputedTextLength();
text.getSubStringLength(0, 3);
text.getStartPositionOfChar(0);                  // SVGPoint on the baseline
text.getEndPositionOfChar(0);
text.getExtentOfChar(0);                         // SVGRect
text.getRotationOfChar(0);                       // degrees
text.getCharNumAtPosition({ x: 10, y: 20 });     // -1 for none
text.selectSubString(0, 3);

// ── A page's <svg> as a file ─────────────────────────────────────────────────

// The text of an .svg file that other programs show as the page does. What
// sheets give is written on each element, as presentation attributes (in
// `style` where SVG has none, as for blur() and mix-blend-mode); its size and a
// viewBox are given; what it refers to elsewhere in the page (an icon sheet's
// symbols, another <svg>'s gradients) is copied into a <defs>; blob: images
// become data: URLs and other links absolute. <style>, <script> and on*
// attributes are left out. <animate> and its kin stay; a CSS or script
// animation is written as it stands now. The <svg> has to be in the document.
// HTML in a <foreignObject> keeps its own markup only, without the page's sheets.
bro.svg.serialize(svg);
bro.svg.serialize(svg, { fonts: 'embed' });      // with the fonts of its <text> in it, as WOFF2 with
                                                 // only the characters used; a font whose file forbids
                                                 // it is left named, as all are by default ('name')
bro.svg.serialize(svg, { standalone: false });   // its markup as it is, as XMLSerializer writes it
