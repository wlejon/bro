// graphics.comfort.reduceMotion is @media (prefers-reduced-motion: reduce)
// in the app's document, its matchMedia, and the system panels'; an app whose
// policy turns comfort off keeps no-preference.

bro.settings.reset('graphics');
const style = document.createElement('style');
style.textContent = 'body { width: 10px; } @media (prefers-reduced-motion: reduce) { body { width: 20px; } }';
document.head.appendChild(style);
flush();

const width = () => { advanceTime(16); return document.body.getBoundingClientRect().width; };
assert(width() === 10, 'no preference by default');
assert(!matchMedia('(prefers-reduced-motion: reduce)').matches, 'matchMedia agrees');

bro.settings.set('graphics.comfort.reduceMotion', true);
assert(waitUntil(() => width() === 20), 'reduce applies to the page');
assert(matchMedia('(prefers-reduced-motion: reduce)').matches, 'and matchMedia');

bro.video.output.allow({ comfort: false });
assert(waitUntil(() => width() === 10), 'an app with comfort off keeps no-preference');
bro.video.output.allow(true);
assert(waitUntil(() => width() === 20), 'and back');

bro.settings.reset('graphics');
assert(waitUntil(() => width() === 10), 'reset');
console.log('PASS reduced motion');
