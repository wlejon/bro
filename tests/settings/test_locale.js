// Language and region (engine/locale_prefs.h, util/locale_data.h):
//   - the viewer's locale is every page's default: Intl, toLocale*String,
//     navigator.language(s), bro.locale; window's languagechange fires
//   - the region's own formats, and the viewer's clock and date order over them
//   - a page naming another locale gets that locale's formats, untouched
//   - measures written the viewer's way

bro.settings.reset('locale', { scope: 'both' });
const when = new Date(2026, 11, 16, 13, 5, 9);   // Wednesday
const eq = (a, b, what) => assert(a === b, what + ': "' + a + '" (wanted "' + b + '")');

let changes = 0;
window.addEventListener('languagechange', () => changes++);

bro.settings.set('locale.language', 'de-DE');
eq(changes, 1, 'languagechange fired');
eq(navigator.language, 'de-DE', 'navigator.language');
eq(navigator.languages[0], 'de-DE', 'navigator.languages first');
eq(navigator.languages[1], 'de', 'then its language');
eq(bro.locale.language, 'de-DE', 'bro.locale.language');
eq(new Intl.NumberFormat().resolvedOptions().locale, 'de-DE', 'Intl default');
eq((1234567.891).toLocaleString(), '1.234.567,891', 'number');
eq(when.toLocaleDateString(), '16.12.2026', 'date');
eq(when.toLocaleTimeString(), '13:05:09', 'time');
eq(when.toLocaleString(), '16.12.2026, 13:05:09', 'date and time');
eq(when.toLocaleDateString(undefined, { weekday: 'long', year: 'numeric', month: 'long', day: 'numeric' }),
   'Mittwoch, 16. Dezember 2026', 'long date');
eq(bro.locale.firstDayOfWeek, 1, 'week starts Monday');
eq(bro.locale.units, 'metric', 'metric');
eq(bro.locale.formatTemperature(21.4), '21\u00a0°C', 'temperature');
eq(bro.locale.formatDistance(4200), '4,2\u00a0km', 'distance');

// The viewer's own clock and date order over the region's.
bro.settings.set('locale.hourCycle', '12');
eq(when.toLocaleTimeString(), '1:05:09 PM', 'a 12-hour clock in de');
eq(new Intl.DateTimeFormat(undefined, { hour: 'numeric', minute: 'numeric' }).resolvedOptions().hourCycle, 'h12', 'resolved h12');
bro.settings.set('locale.dateOrder', 'ymd');
eq(when.toLocaleDateString(), '2026.12.16', 'year first');
// A page naming its locale gets it as it is.
eq(when.toLocaleDateString('de-DE') === '2026.12.16', true, 'the viewer\'s locale named is still the viewer\'s');
eq(when.toLocaleDateString('en-GB'), '16/12/2026', 'en-GB as itself');
eq(when.toLocaleTimeString('en-US'), '1:05:09 PM', 'en-US as itself');
eq(when.toLocaleDateString('ja-JP', { year: 'numeric', month: 'long', day: 'numeric' }), '2026年12月16日', 'ja long date');
eq((1234567.5).toLocaleString('en-IN'), '12,34,567.5', 'Indian grouping');
eq((1234.5).toLocaleString('es-ES'), '1234,5', 'es-ES leaves four digits ungrouped');

// The United States: 12-hour, month first, Sunday, imperial, Fahrenheit.
bro.settings.reset('locale', { scope: 'both' });
bro.settings.set('locale.language', 'en-US');
eq(when.toLocaleString(), '12/16/2026, 1:05:09 PM', 'en-US date and time');
eq(bro.locale.hourCycle, 'h12', 'h12');
eq(bro.locale.firstDayOfWeek, 7, 'Sunday');
eq(bro.locale.formatTemperature(21), '70\u00a0°F', 'Fahrenheit');
eq(bro.locale.formatDistance(4200), '2.6\u00a0mi', 'miles');
bro.settings.set('locale.units', 'metric');
bro.settings.set('locale.temperature', 'celsius');
eq(bro.locale.formatDistance(850), '850\u00a0m', 'metres when chosen');
eq(bro.locale.formatTemperature(21), '21\u00a0°C', 'Celsius when chosen');
bro.settings.set('locale.hourCycle', '24');
eq(when.toLocaleTimeString(), '13:05:09', 'a 24-hour clock in en-US');

// A region with no row of its own keeps its week and measures.
bro.settings.set('locale.language', 'en-DE');
bro.settings.set('locale.units', 'auto');
eq(bro.locale.firstDayOfWeek, 1, 'en-DE: Monday');
eq(bro.locale.units, 'metric', 'en-DE: metric');

bro.settings.reset('locale', { scope: 'both' });
console.log('PASS');
