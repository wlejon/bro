// Intl.Segmenter and Temporal, as a page has them.

// --- Intl.Segmenter -------------------------------------------------------
const family = '\u{1F468}\u200D\u{1F469}\u200D\u{1F467}';
const letters = [...new Intl.Segmenter('en', { granularity: 'grapheme' }).segment('e\u0301' + family + '!')];
assert(letters.map(s => s.segment).join('|') === 'e\u0301|' + family + '|!', 'an accent and an emoji family are one letter each');
assert(letters.map(s => s.index).join() === '0,2,10', 'an index counts UTF-16 units');

const words = [...new Intl.Segmenter('en', { granularity: 'word' }).segment("It's 3.5 km, no?")];
assert(words.filter(w => w.isWordLike).map(w => w.segment).join('|') === "It's|3.5|km|no", 'words without the punctuation');
const sentences = [...new Intl.Segmenter('en', { granularity: 'sentence' }).segment('One. Two? Three')];
assert(sentences.map(s => s.segment).join('|') === 'One. |Two? |Three', 'sentences keep their spaces');
assert(Object.prototype.toString.call(Intl) === '[object Intl]', 'Intl keeps its tag');

// --- Temporal -------------------------------------------------------------
const date = Temporal.PlainDate.from('2026-01-31');
assert(String(date.add({ months: 1 })) === '2026-02-28', 'a month on from the 31st');
assert(date.until('2026-12-25', { largestUnit: 'month' }).toString() === 'P10M25D', 'a span in months and days');
const before = Temporal.ZonedDateTime.from('2026-03-08T01:30[America/New_York]');
assert(String(before.add({ hours: 1 })) === '2026-03-08T03:30:00-04:00[America/New_York]', 'an hour on, over the change to summer time');

// The clock is the one Date reads.
const by = Date.now();
const now = Temporal.Now.instant().epochMilliseconds;
assert(now >= by && now <= Date.now(), 'Temporal.Now is Date.now');
assert(Temporal.Now.timeZoneId() === new Intl.DateTimeFormat().resolvedOptions().timeZone, 'one time zone for all');

// A plain date is shown as the day it names, whatever the machine's zone.
const format = new Intl.DateTimeFormat('en-US', { year: 'numeric', month: 'long', day: 'numeric' });
assert(format.format(date) === 'January 31, 2026', 'DateTimeFormat takes a PlainDate: ' + format.format(date));
assert(date.toLocaleString('en-US', { dateStyle: 'long' }) === 'January 31, 2026', 'toLocaleString: ' + date.toLocaleString('en-US', { dateStyle: 'long' }));
const noon = Temporal.PlainTime.from('12:05');
const clock = new Intl.DateTimeFormat('en-US', { hour: 'numeric', minute: '2-digit' }).format(noon);
assert(clock === '12:05 PM', 'and a PlainTime: ' + clock);
let refused = '';
try { format.format(before); } catch (e) { refused = e.name; }
assert(refused === 'TypeError', 'a ZonedDateTime is refused, having a zone of its own');
