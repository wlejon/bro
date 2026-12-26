#pragma once

#include "css/mathml_styles.h"

namespace bro::engine {

// Browser-like default stylesheet applied before any app styles.
// Provides sensible visual defaults so apps render correctly without
// requiring an explicit stylesheet.  Roughly follows the CSS 2.1
// default rendering spec + common browser UA sheet conventions.
inline constexpr const char* kDefaultStyles = R"CSS(

html {
    display: block;
    background-color: #fff;
    color: #000;
    font-family: Arial, Helvetica, sans-serif;
    /* medium, not 16px: the keyword resolves to 13px inside generic
       monospace (Chromium quirk) and 16px everywhere else; a fixed px
       value here would kill that re-resolution chain. */
    font-size: medium;
    line-height: normal;
}

/* ---------- Hidden elements ---------- */

head, title, meta, link, style, script, noscript, datalist, area {
    display: none;
}

[hidden] {
    display: none;
}

/* Sound without controls has nothing to show. */
audio:not([controls]) {
    display: none;
}
audio[controls] {
    width: 300px;
    height: 54px;
}

/* ---------- Directionality ---------- */
/* The HTML `dir` attribute is a presentational hint for the `direction`
   property (HTML §15.3.3). A nested dir="ltr"/"rtl" overrides the inherited
   direction, which is how ltr islands inside an rtl block resolve. */
[dir="ltr"] { direction: ltr; }
[dir="rtl"] { direction: rtl; }

/* ---------- Block-level elements ---------- */

body, div, p, pre, section, article, nav, aside, header, footer, main,
figure, figcaption, blockquote, fieldset, form, details, summary,
address, hgroup, search, dl, dt, dd, dialog, canvas {
    display: block;
}

body {
    margin: 8px;
}

h1, h2, h3, h4, h5, h6 {
    display: block;
    font-weight: bold;
}

h1 { font-size: 2em; margin-top: 0.67em; margin-bottom: 0.67em; }
h2 { font-size: 1.5em; margin-top: 0.83em; margin-bottom: 0.83em; }
h3 { font-size: 1.17em; margin-top: 1em; margin-bottom: 1em; }
h4 { font-size: 1em; margin-top: 1.33em; margin-bottom: 1.33em; }
h5 { font-size: 0.83em; margin-top: 1.67em; margin-bottom: 1.67em; }
h6 { font-size: 0.67em; margin-top: 2.33em; margin-bottom: 2.33em; }

p { margin-top: 1em; margin-bottom: 1em; }

blockquote { margin: 1em 40px; }
figure { margin: 1em 40px; }
dl { margin-top: 1em; margin-bottom: 1em; }
dd { margin-left: 40px; }
address { font-style: italic; }

ul, ol { display: block; padding-left: 40px; margin-top: 1em; margin-bottom: 1em; }
li { display: list-item; }
ul { list-style-type: disc; }
ol { list-style-type: decimal; }
ol[type="a"], li[type="a"] { list-style-type: lower-alpha; }
ol[type="A"], li[type="A"] { list-style-type: upper-alpha; }
ol[type="i"], li[type="i"] { list-style-type: lower-roman; }
ol[type="I"], li[type="I"] { list-style-type: upper-roman; }
ul[type="disc"] { list-style-type: disc; }
ul[type="circle"] { list-style-type: circle; }
ul[type="square"] { list-style-type: square; }
/* Nested lists: no vertical margins, and ul markers cycle disc → circle →
   square by nesting depth (matches the HTML rendering spec / Chromium). */
ul ul, ul ol, ol ul, ol ol { margin-top: 0; margin-bottom: 0; }
ul ul, ol ul { list-style-type: circle; }
ul ul ul, ul ol ul, ol ul ul, ol ol ul { list-style-type: square; }

table { display: table; border-collapse: separate; border-spacing: 2px; box-sizing: border-box; }
thead { display: table-header-group; }
tbody { display: table-row-group; }
tfoot { display: table-footer-group; }
tr { display: table-row; }
td, th { display: table-cell; padding: 1px; vertical-align: middle; }
th { font-weight: bold; text-align: center; }
caption { display: table-caption; text-align: center; }
colgroup { display: table-column-group; }
col { display: table-column; }

b, strong { font-weight: bold; }
i, em { font-style: italic; }
u, ins { text-decoration: underline; }
abbr[title] { text-decoration: underline dotted; }
s, strike, del { text-decoration: line-through; }
small { font-size: 0.83em; }
sub { font-size: 0.83em; vertical-align: sub; }
sup { font-size: 0.83em; vertical-align: super; }
mark { background-color: yellow; }

span, a, abbr, cite, q { display: inline; }
br { display: inline; }

/* Inline quotations: the UA wraps <q> content in locale quote marks via
   generated content, honouring the (inherited) `quotes` property and the
   current quote-nesting depth. */
q::before { content: open-quote; }
q::after  { content: close-quote; }

/* A printed footnote's number in the text and before the note. */
::footnote-call   { content: counter(footnote); font-size: 0.83em; line-height: 0; vertical-align: super; }
::footnote-marker { content: counter(footnote) ". "; }

/* ---------- Form controls ---------- */

/* Controls take the UA's control font (Chromium's -webkit-small-control)
   and reset the text properties they would otherwise inherit from the
   page: a page in `font: bold 20px Monospace` still has 13.3333px regular
   buttons. */
input, textarea, select, button {
    appearance: auto;
    font-style: normal;
    font-weight: 400;
    font-size: 13.3333px;
    font-family: Arial;
    line-height: normal;
    letter-spacing: normal;
    word-spacing: normal;
    text-transform: none;
    text-indent: 0;
    text-align: start;
}
textarea {
    font-family: monospace;
}

button, input[type="button"], input[type="submit"], input[type="reset"] {
    display: inline-block;
    box-sizing: border-box;
    padding: 1px 6px;
    border: 2px solid #767676;
    border-radius: 3px;
    background-color: ButtonFace;
    color: ButtonText;
    text-align: center;
    cursor: pointer;
}

input, textarea, select {
    display: inline-block;
    padding: 1px 2px;
    border: 2px solid #767676;
    background-color: Field;
    color: FieldText;
}

/* Text-entry surfaces get the I-beam. Browsers reach this through
   `cursor: auto` refinement over editable text; bro's hit test targets
   elements (not text runs), so the UA sheet states it directly. The
   non-text input types below override back to the arrow; button-like
   inputs already win via their higher-specificity `cursor: pointer`
   rule above. */
input, textarea {
    cursor: text;
}
input[type="checkbox"], input[type="radio"], input[type="range"],
input[type="color"], select {
    cursor: default;
}
[contenteditable] {
    cursor: text;
}
[contenteditable="false"] {
    cursor: default;
}

/* Text-like inputs derive their width from the `size` attribute (default 20)
   against the resolved font — computed in ElInput::getContentSize, not a
   fixed px value, so the box grows with `font-size` the way browsers do. */

textarea {
    box-sizing: content-box;
    padding: 2px;
    border: 1px solid #767676;
}

select {
    box-sizing: border-box;
    padding: 0;
    border: 1px solid #767676;
    background-color: ButtonFace;
}

/* The native terminal (layout/el_terminal.h): a block of cells in a
   monospace face. The colours match its default palette, so padding and the
   cell area read as one surface. */
terminal {
    display: block;
    font-family: monospace;
    background-color: #0c0c0c;
    color: #cccccc;
    cursor: text;
}

input[type="checkbox"] {
    box-sizing: border-box;
    width: 13px;
    height: 13px;
    padding: 0;
    border: none;
    background-color: transparent;
    margin: 3px 3px 3px 4px;
}

input[type="radio"] {
    box-sizing: border-box;
    width: 13px;
    height: 13px;
    padding: 0;
    border: none;
    background-color: transparent;
    margin: 3px 3px 0px 5px;
}

input[type="range"] {
    padding: 0;
    border: none;
    background-color: transparent;
    height: 20px;
}

input[type="color"] {
    padding: 0;
    border: none;
    background-color: transparent;
}

input[type="hidden"] {
    display: none;
}

/* Disabled controls dim their text (Chromium's light-mode UA value); only
   text-entry fields also wash out their background — checkbox/radio/range/
   color/button-likes keep their own backgrounds. */
input:disabled, textarea:disabled {
    color: rgb(84, 84, 84);
    cursor: default;
}
input:disabled:not([type="checkbox"], [type="radio"], [type="range"],
                   [type="color"], [type="button"], [type="submit"],
                   [type="reset"]),
textarea:disabled {
    background-color: rgba(239, 239, 239, 0.3);
}

/* Options live in the select's popup, never in document flow (layout_node_adapter
   skips laying out <select> children, element_geometry returns an empty rect, and
   computedProperty returns the specified width/height). Computed display matches
   Chromium's UA sheet (`option { display: block }`). */
option {
    display: block;
    padding: 0 2px 1px 2px;
}

/* ---------- fieldset / legend ---------- */

fieldset {
    margin-left: 2px;
    margin-right: 2px;
    padding: 0.35em 0.75em 0.625em;
    /* ThreedFace — matches Chromium's UA sheet (2px groove ThreedFace). */
    border: 2px groove #f0f0f0;
}

legend {
    display: block;
    padding-left: 2px;
    padding-right: 2px;
}

/* ---------- progress / meter ---------- */

progress {
    display: inline-block;
    box-sizing: border-box;
    width: 160px;
    height: 16px;
    vertical-align: -0.2em;
}

meter {
    display: inline-block;
    box-sizing: border-box;
    width: 80px;
    height: 16px;
    vertical-align: -0.2em;
}

template {
    display: none;
}

/* ---------- <details> / <summary> ---------- */
/* When the <details> element is not open, everything except its <summary>
   flow-collapses: still laid out (geometry queries return real boxes) but
   contributing no height, never painted and never hit. On a page with a
   ::details-content rule, or in a flex or grid <details>, its box does that
   for all of it instead (dom/details_content.h). Clicking the
   <summary> toggles the [open] attribute (see the click handler in
   replaced_elements.cpp), and CSS does the rest. */

a:focus-visible, button:focus-visible, summary:focus-visible, select:focus-visible,
input[type="checkbox"]:focus-visible, input[type="radio"]:focus-visible, input[type="range"]:focus-visible,
input[type="button"]:focus-visible, input[type="submit"]:focus-visible, input[type="reset"]:focus-visible,
[role][tabindex]:focus-visible {
    outline: 2px solid #1a73e8;
    outline-offset: 1px;
}
details > summary {
    display: list-item;
    list-style-type: disclosure-closed;
    list-style-position: inside;
    cursor: pointer;
}

details[open] > summary {
    list-style-type: disclosure-open;
}

details:not([open]) > *:not(summary) {
    -x-flow-collapse: collapse;
}

/* ---------- <dialog> ---------- */
/* HTML §15.3.1's rendering: a closed dialog is not rendered; an open one is
   an absolutely positioned, horizontally centred, content-sized box.
   show() / showModal() / close() toggle [open] (host_dialog.cpp).
   showModal() also puts the dialog in the top layer (dom::Document), where it
   paints above everything over its ::backdrop, and makes it :modal — fixed
   to the viewport and centred on both axes. */

dialog:not([open]) {
    display: none;
}

dialog {
    position: absolute;
    left: 0;
    right: 0;
    width: fit-content;
    height: fit-content;
    margin: auto;
    border: solid;
    padding: 1em;
    background-color: Canvas;
    color: CanvasText;
}

dialog:modal {
    position: fixed;
    top: 0;
    bottom: 0;
    max-width: calc(100% - 6px - 2em);
    max-height: calc(100% - 6px - 2em);
    overflow: auto;
    visibility: visible;
}

[popover]:not(:popover-open):not(dialog[open]) {
    display: none;
}

dialog:popover-open {
    display: block;
}

[popover] {
    position: fixed;
    top: 0;
    right: 0;
    bottom: 0;
    left: 0;
    width: fit-content;
    height: fit-content;
    margin: auto;
    border: solid;
    padding: 0.25em;
    overflow: auto;
    background-color: Canvas;
    color: CanvasText;
}

/* The box painted under every top-layer element, over the rest of the page
   (CSS Position 4 §backdrop). Only a modal dialog gets a visible one. */
::backdrop {
    position: fixed;
    top: 0;
    right: 0;
    bottom: 0;
    left: 0;
}

dialog:modal::backdrop {
    background-color: rgba(0, 0, 0, 0.1);
}

/* ---------- Fullscreen ---------- */
/* An element shown fullscreen (host_fullscreen.cpp) covers the window,
   whatever the page sizes it to otherwise; a picture keeps its proportions. */

:not(:root):fullscreen {
    position: fixed !important;
    top: 0 !important;
    right: 0 !important;
    bottom: 0 !important;
    left: 0 !important;
    margin: 0 !important;
    box-sizing: border-box !important;
    min-width: 0 !important;
    max-width: none !important;
    min-height: 0 !important;
    max-height: none !important;
    width: 100% !important;
    height: 100% !important;
    transform: none !important;
    object-fit: contain;
}

:not(:root):fullscreen::backdrop {
    background-color: black;
}

/* ---------- Links ---------- */

a:any-link, area:any-link {
    color: #00e;
    text-decoration: underline;
    cursor: pointer;
}

/* ---------- Horizontal rule ---------- */

/* HTML rendering spec: hr is a block with inset 1px borders whose color
   derives from `color: gray`, centered by auto inline margins when a width
   is set. */
hr {
    display: block;
    overflow: hidden;
    margin-top: 0.5em;
    margin-bottom: 0.5em;
    margin-left: auto;
    margin-right: auto;
    border-style: inset;
    border-width: 1px;
    color: gray;
}

/* ---------- Code / preformatted ---------- */

code, kbd, samp {
    font-family: monospace;
}

pre {
    font-family: monospace;
    white-space: pre;
    margin-top: 1em;
    margin-bottom: 1em;
}

/* ---------- SVG ---------- */

svg {
    display: inline-block;
    overflow: hidden;
}

/* Chromium computes SVG <text> as a block-level box (getComputedStyle reports
   display:block); <tspan> stays inline. Match so computed-style parity holds. */
text {
    display: block;
}

/* SVG viewports clip their content by default (UA sheet). */
marker, symbol, pattern {
    overflow: hidden;
}

/* An SVG element is transformed about its user space's origin (CSS Transforms
   1 §4). layout/svg_image.cpp keeps the same rules for SVG images. */
g, path, rect, circle, ellipse, line, polyline, polygon, text, tspan, use, image, foreignObject, switch, svg a, svg svg {
    transform-origin: 0 0;
}

)CSS" R"CSS(
/* ---------- Ruby ---------- */

ruby { display: ruby; }
rt {
    display: ruby-text;
    font-size: 50%;
    line-height: normal;
    white-space: nowrap;
    text-indent: 0;
    text-emphasis-style: none;
}
rp { display: none; }

/* An image button is its picture, with no box of a field about it. */
input[type="image"] {
    padding: 0;
    border: none;
    background-color: transparent;
    cursor: pointer;
}
input[type="image"]:disabled {
    background-color: transparent;
    cursor: default;
}
input[type="image"]:focus-visible {
    outline: 2px solid #1a73e8;
    outline-offset: 1px;
}

/* ---------- Base selects ---------- */

/* A drop-down select of `appearance: base-select`, and what is in it, laid out
   from elements (dom/base_select.h); :state(-x-base) is all of those. */
select:state(-x-base) {
    display: inline-flex;
    box-sizing: border-box;
    min-width: 24px;
    min-height: 24px;
    padding: 0.25em 0.5em;
    gap: 0.5em;
    border: 1px solid currentcolor;
    border-radius: 0.5em;
    background-color: transparent;
    color: inherit;
    font: inherit;
    letter-spacing: inherit;
    word-spacing: inherit;
    white-space: normal;
    user-select: none;
}
select:state(-x-base):hover { background-color: rgba(128, 128, 128, 0.12); }
select:state(-x-base):active { background-color: rgba(128, 128, 128, 0.24); }
select:state(-x-base):disabled {
    color: GrayText;
    background-color: transparent;
    cursor: not-allowed;
}

select:state(-x-base) > button:first-child {
    display: contents;
    color: inherit;
    font: inherit;
    letter-spacing: inherit;
    word-spacing: inherit;
    text-align: inherit;
    cursor: inherit;
}

select::picker-icon {
    content: counter(fake-counter-name, disclosure-open);
    display: block;
    margin-left: auto;
}

select::picker(select) {
    display: block;
    box-sizing: border-box;
    position: fixed;
    top: auto;
    right: auto;
    bottom: auto;
    left: auto;
    margin: 0;
    padding: 0;
    min-width: anchor-size(width);
    max-height: 100%;
    border: 1px solid CanvasText;
    overflow: auto;
    background-color: Canvas;
    color: CanvasText;
    cursor: default;
    position-area: block-end span-inline-end;
    position-try-order: most-block-size;
    position-try-fallbacks: block-start span-inline-end, block-end span-inline-start, block-start span-inline-start;
}

option:state(-x-base) {
    display: flex;
    align-items: center;
    gap: 0.5em;
    min-width: 24px;
    min-height: 24px;
    padding: 0 0.5em;
    white-space: nowrap;
    user-select: none;
}
option:state(-x-base):hover { background-color: rgba(128, 128, 128, 0.16); }
option:state(-x-base):active { background-color: rgba(128, 128, 128, 0.32); }
option:state(-x-base):disabled {
    color: GrayText;
    background-color: transparent;
}
option:state(-x-base):focus-visible {
    outline: 2px solid #1a73e8;
    outline-offset: -2px;
}
option:state(-x-base)::checkmark { content: "\2713" / ""; }
option:state(-x-base):not(:checked)::checkmark { visibility: hidden; }

optgroup:state(-x-base) {
    display: block;
    font-weight: 700;
}
optgroup:state(-x-base)[label]::before {
    content: attr(label);
    display: block;
    padding: 0 0.5em;
}
optgroup:state(-x-base) option:state(-x-base) { font-weight: 400; }
legend:state(-x-base) {
    display: block;
    padding: 0 0.5em;
    font-weight: 700;
}

/* A list box: as many options high as `size` says. */
select:state(-x-base-list) {
    display: inline-block;
    height: calc(24px * attr(size type(<number>), 4) + 2px);
    padding: 0;
    overflow: auto;
}
select:state(-x-base-list):hover, select:state(-x-base-list):active { background-color: transparent; }
select:state(-x-base-list) > button:first-child { display: none; }

/* ---------- View transitions ---------- */

/* engine/view_transitions.cpp sets the --ua-vt- values on each pseudo-element
   as it resolves: where a captured element is, and what the parts of its
   group take from the group's own animation. */
:root {
    view-transition-name: root;
}

::view-transition {
    position: fixed;
    top: 0;
    right: 0;
    bottom: 0;
    left: 0;
}

::view-transition-group(*) {
    position: absolute;
    top: 0;
    left: 0;
    width: var(--ua-vt-width);
    height: var(--ua-vt-height);
    transform: var(--ua-vt-transform);
    mix-blend-mode: var(--ua-vt-blend);
    backdrop-filter: var(--ua-vt-backdrop);
    animation-name: var(--ua-vt-animation);
    animation-duration: 0.25s;
    animation-fill-mode: both;
}

::view-transition-image-pair(*) {
    position: absolute;
    top: 0;
    right: 0;
    bottom: 0;
    left: 0;
    isolation: var(--ua-vt-isolation);
    animation-duration: var(--ua-vt-duration);
    animation-delay: var(--ua-vt-delay);
    animation-timing-function: var(--ua-vt-timing);
    animation-fill-mode: var(--ua-vt-fill);
}

::view-transition-group-children(*) {
    position: absolute;
    top: 0;
    right: 0;
    bottom: 0;
    left: 0;
}

::view-transition-old(*),
::view-transition-new(*) {
    position: absolute;
    top: 0;
    left: 0;
    width: 100%;
    height: auto;
    mix-blend-mode: var(--ua-vt-blend);
    animation-name: var(--ua-vt-animation);
    animation-duration: var(--ua-vt-duration);
    animation-delay: var(--ua-vt-delay);
    animation-timing-function: var(--ua-vt-timing);
    animation-fill-mode: var(--ua-vt-fill);
}

@keyframes -ua-view-transition-fade-out {
    to { opacity: 0; }
}

@keyframes -ua-view-transition-fade-in {
    from { opacity: 0; }
}

/* Its values are each group's own: where its old picture was. */
@keyframes -ua-view-transition-group {
    from { transform: none; width: 0; height: 0; }
}

)CSS" HTMLAYOUT_MATHML_STYLES;

} // namespace bro::engine
