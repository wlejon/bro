// <embed> and <object>: a page, an SVG image and a picture shown in them, the
// events, an <object>'s fallback, a source changed, and what the elements say.
// (Paths are the test app's: tests/test_app/iframe_child is a page.)

const PNG = 'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==';
const PAGE = 'iframe_child/index.html';

function make(tag, attributes, parent = document.body) {
    const el = document.createElement(tag);
    el.events = [];
    for (const type of ['load', 'error'])
        el.addEventListener(type, (e) => el.events.push(`${type} ${e.isTrusted} ${e.bubbles} ${e.target === el}`));
    for (const [name, value] of Object.entries(attributes)) el.setAttribute(name, value);
    parent.appendChild(el);
    return el;
}
const settled = (el) => waitUntil(() => el.events.length > 0);

// --- a page ---------------------------------------------------------------------
const page = make('object', { data: PAGE, width: '100', height: '50' });
assert(settled(page) && page.events.join() === 'load true false true', `a page's load: ${page.events}`);
assert(page.contentWindow && page.contentWindow.frameElement === page, 'its window is the frame\'s');
assert(page.contentDocument && page.contentDocument !== document, 'and its document');
assert(page.getSVGDocument() === null, 'which is not an SVG image\'s');
assert(getComputedStyle(page).width === '100px' && getComputedStyle(page).height === '50px', 'sized by its attributes');

const embed = make('embed', { src: PAGE, type: 'text/html' });
assert(settled(embed) && embed.events[0].startsWith('load'), 'an <embed> of a page loads');
assert(embed.offsetWidth === 300 && embed.offsetHeight === 150, `300 by 150 unless told: ${embed.offsetWidth}x${embed.offsetHeight}`);
assert(!('contentDocument' in embed), 'an <embed> has no contentDocument');

// --- an SVG image ---------------------------------------------------------------
const svgBlob = new Blob(['<svg xmlns="http://www.w3.org/2000/svg" width="40" height="20"><rect width="40" height="20" fill="red"/></svg>'],
                         { type: 'image/svg+xml' });
const svg = make('object', { data: URL.createObjectURL(svgBlob) });
assert(settled(svg) && svg.events[0].startsWith('load'), 'an SVG image loads');
assert(svg.getSVGDocument() && svg.getSVGDocument() === svg.contentDocument, 'getSVGDocument is its document');
assert(svg.getSVGDocument().documentElement.localName === 'svg', 'the <svg> itself');

// --- a picture ------------------------------------------------------------------
const picture = make('object', { data: PNG, type: 'image/png', width: '30' });
assert(settled(picture) && picture.events[0].startsWith('load'), 'a picture loads');
assert(picture.contentWindow === null && picture.contentDocument === null, 'and is no document');
flush();
assert(picture.offsetWidth === 30 && picture.offsetHeight === 30, `in its own proportions: ${picture.offsetWidth}x${picture.offsetHeight}`);

// --- the fallback ---------------------------------------------------------------
const missing = document.createElement('object');
missing.data = 'no_such_page.html';
const inside = make('embed', { src: PAGE }, missing);
const words = missing.appendChild(document.createElement('p'));
words.textContent = 'instead';
missing.addEventListener('error', () => { missing.failed = true; });
document.body.appendChild(missing);
assert(waitUntil(() => missing.failed), 'an <object> that finds nothing has an error event');
assert(settled(inside), 'and what is in it loads');
flush();
assert(words.offsetHeight > 0, 'and shows');
assert(missing.contentDocument === null, 'it has no document');

const shown = document.createElement('object');
shown.data = PAGE;
const unused = make('embed', { src: PAGE }, shown);
let shownLoaded = false;
shown.addEventListener('load', () => { shownLoaded = true; });
document.body.appendChild(shown);
assert(waitUntil(() => shownLoaded), 'an <object> that finds its page loads');
advanceTime(50);
flush();
assert(unused.events.length === 0 && unused.offsetHeight === 0, 'and what is in it does not');

const plugin = make('object', { data: 'data:application/x-none,a', type: 'application/x-none' });
plugin.textContent = 'words';
flush();
assert(plugin.contentWindow === null && plugin.offsetWidth > 0, 'a type nothing shows is the fallback at once');

// --- another source ---------------------------------------------------------------
missing.failed = false;
let again = false;
missing.addEventListener('load', (e) => { if (e.target === missing) again = true; });
missing.data = PAGE;
assert(waitUntil(() => again), 'data set again loads that');
flush();
assert(missing.contentDocument && words.offsetHeight === 0, 'in place of the fallback');

page.events.length = 0;
page.removeAttribute('data');
flush();
advanceTime(50);
flush();
assert(page.contentDocument === null, 'and without one it shows nothing');

// --- the constructors ---------------------------------------------------------------
for (const name of ['Audio', 'Image']) {
    const f = globalThis[name];
    let thrown = null;
    try { (0, f)(); } catch (e) { thrown = e; }
    assert(thrown instanceof TypeError, `${name}() without new is a TypeError: ${thrown}`);
}
assert(new Audio() instanceof HTMLAudioElement && new Image() instanceof HTMLImageElement, 'with it, an element');
console.log('test_embed_object: OK');
