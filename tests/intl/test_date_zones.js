// Intl.DateTimeFormat in a time zone, its parts, and relative times.
const at = Date.UTC(2026, 11, 24, 3, 5, 9), f = (o, l = 'en-US', t = at) => new Intl.DateTimeFormat(l, o).format(t);
const is = (got, want) => assert(got === want, `"${got}", not "${want}"`);
const threw = (g) => { try { g(); return ''; } catch (e) { return e.name; } };
is(f({ timeZone: 'UTC' }), '12/24/2026');
is(f({ timeZone: 'America/Los_Angeles', dateStyle: 'medium' }), 'Dec 23, 2026');
is(f({ timeZone: 'Asia/Tokyo', hour: '2-digit', minute: '2-digit', hour12: false }), '12:05');
is(f({ timeZone: 'Asia/Kolkata', hour: 'numeric', minute: 'numeric' }), '8:35 AM');
is(f({ timeZone: 'Europe/Paris', hour: 'numeric', hourCycle: 'h23' }, 'en-US', Date.UTC(2026, 6, 1, 12)), '14');
is(f({ timeZone: 'America/New_York', hour: 'numeric', timeZoneName: 'short' }), '10 PM EST');
is(f({ timeZone: 'UTC', month: 'short', day: 'numeric' }), 'Dec 24');
is(f({ timeZone: 'UTC', year: '2-digit', month: '2-digit', day: '2-digit' }), '12/24/26');
is(f({ timeZone: 'UTC', weekday: 'narrow' }), 'T');
is(f({ timeZone: 'UTC', year: 'numeric', month: '2-digit', day: '2-digit' }, 'en-US', Date.UTC(1969, 0, 2)), '01/02/1969');
const parts = new Intl.DateTimeFormat('en-US', { timeZone: 'UTC', dateStyle: 'medium', timeStyle: 'medium' }).formatToParts(at);
is(parts.map((p) => p.type).filter((t) => t !== 'literal').join(), 'month,day,year,hour,minute,second,dayPeriod');
is(parts.map((p) => p.value).join(''), f({ timeZone: 'UTC', dateStyle: 'medium', timeStyle: 'medium' }));
is(threw(() => f({ timeZone: 'Mars/Olympus' })), 'RangeError'); is(threw(() => f({}, 'en', NaN)), 'RangeError');
is(new Date(NaN).toLocaleDateString(), 'Invalid Date');
is(new Date(at).toLocaleString('en-US', { timeZone: 'europe/paris' }), '12/24/2026, 4:05:09 AM');
is(new Intl.DateTimeFormat('en', { timeZone: 'europe/paris' }).resolvedOptions().timeZone, 'Europe/Paris');
const here = Intl.DateTimeFormat().resolvedOptions().timeZone; assert(here && f({ timeZone: here, timeStyle: 'short' }) === f({ timeStyle: 'short' }), 'here: ' + here);
for (const m of [0, 3, 6, 10]) { const d = new Date(2026, m, 15, 9, 30); is(f({ hour: 'numeric', minute: 'numeric', hour12: false }, 'en-US', d), '9:30'.padStart(f({ hour: 'numeric', minute: 'numeric', hour12: false }, 'en-US', d).length, '0')); }
const r = (v, u, o) => new Intl.RelativeTimeFormat('en', o).format(v, u), auto = { numeric: 'auto' };
is(r(-1, 'day'), '1 day ago'); is(r(-1, 'day', auto), 'yesterday'); is(r(1, 'weeks', auto), 'next week'); is(r(0, 'second', auto), 'now');
is(r(0, 'month', auto), 'this month'); is(r(2500, 'hours'), 'in 2,500 hours'); is(r(-1.5, 'minute'), '1.5 minutes ago'); is(r(-3, 'hour', { style: 'short' }), '3 hr. ago');
is(threw(() => r(1, 'fortnight')), 'RangeError');
console.log('date zones ok');

// The long name of a zone's time, which also ends Date's own strings.
{
    const jan = new Date(1767225600000), jul = new Date(1782864000000);
    const long = (d, timeZone) => new Intl.DateTimeFormat('en-US', { timeZone, timeZoneName: 'long' }).formatToParts(d).find((p) => p.type === 'timeZoneName').value;
    for (const [zone, winter, summer] of [
        ['America/Chicago', 'Central Standard Time', 'Central Daylight Time'],
        ['Europe/London', 'Greenwich Mean Time', 'British Summer Time'],
        ['Australia/Lord_Howe', 'Lord Howe Daylight Time', 'Lord Howe Standard Time'],
        ['Asia/Kolkata', 'India Standard Time', 'India Standard Time'],
        ['UTC', 'Coordinated Universal Time', 'Coordinated Universal Time'],
        ['Europe/Istanbul', 'GMT+03:00', 'GMT+03:00'],
    ]) assert(long(jan, zone) === winter && long(jul, zone) === summer, `${zone}: ${long(jan, zone)}, ${long(jul, zone)}`);
    const here = long(jul), text = jul.toString();
    assert(/\((.*)\)/.exec(text)?.[1] === here && jul.toTimeString().endsWith(`(${here})`), `${text} names ${here}`);
    assert(Date.parse(text) === +jul, 'and is read back: ' + text);
}
