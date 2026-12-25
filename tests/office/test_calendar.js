// bro.calendar with files as Google, Outlook and Apple write them.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const file = (...lines) => lines.join('\r\n') + '\r\n';
const at = (list) => list.map((x) => x.start.toISOString().slice(0, 16));

// ---- Google: the last working day of each month, one left out, one moved, one more
const google = bro.calendar.open(file('BEGIN:VCALENDAR', 'PRODID:-//Google Inc//Google Calendar 70.9054//EN', 'VERSION:2.0', 'CALSCALE:GREGORIAN', 'METHOD:PUBLISH', 'X-WR-CALNAME:Work', 'X-WR-TIMEZONE:Europe/Paris',
    'BEGIN:VEVENT', 'DTSTART;TZID=Europe/Paris:20240131T090000', 'DTEND;TZID=Europe/Paris:20240131T100000', 'RRULE:FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-1', 'EXDATE;TZID=Europe/Paris:20240229T090000', 'RDATE;TZID=Europe/Paris:20240410T090000',
    'DTSTAMP:20240101T000000Z', 'UID:pay@google.com', 'LOCATION:Room 1\\, first floor', 'SEQUENCE:0', 'STATUS:CONFIRMED', 'SUMMARY:Pay', ' day', 'END:VEVENT',
    'BEGIN:VEVENT', 'DTSTART;TZID=Europe/Paris:20240502T140000', 'DTEND;TZID=Europe/Paris:20240502T150000', 'DTSTAMP:20240101T000000Z', 'UID:pay@google.com', 'RECURRENCE-ID;TZID=Europe/Paris:20240430T090000', 'SUMMARY:Pay day\\, late', 'END:VEVENT', 'END:VCALENDAR'));
eq([google.name, google.events.length, google.events[0].location], ['Work', 1, 'Room 1, first floor'], 'Google');
const spring = bro.calendar.between(google, '2024-02-01', '2024-06-01', { zone: 'Europe/Paris' });
eq(at(spring), ['2024-03-29T08:00', '2024-04-10T07:00', '2024-05-02T12:00', '2024-05-31T07:00'], 'its days');
eq(spring.map((x) => [x.summary, x.changed]), [['Payday', false], ['Payday', false], ['Pay day, late', true], ['Payday', false]], 'and what they are');
eq(at(bro.calendar.next(google, { after: '2024-05-03', count: 2, zone: 'Europe/Paris' })), ['2024-05-31T07:00', '2024-06-28T07:00'], 'the next two');

// ---- Outlook: a zone only the file knows, in an invitation by mail
const outlook = file('BEGIN:VCALENDAR', 'PRODID:-//Microsoft Corporation//Outlook 16.0 MIMEDIR//EN', 'VERSION:2.0', 'METHOD:REQUEST', 'X-MS-OLK-FORCEINSPECTOROPEN:TRUE',
    'BEGIN:VTIMEZONE', 'TZID:Customized Time Zone', 'BEGIN:STANDARD', 'DTSTART:16010101T020000', 'RRULE:FREQ=YEARLY;BYDAY=1SU;BYMONTH=11', 'TZOFFSETFROM:-0400', 'TZOFFSETTO:-0500', 'END:STANDARD',
    'BEGIN:DAYLIGHT', 'DTSTART:16010101T020000', 'RRULE:FREQ=YEARLY;BYDAY=2SU;BYMONTH=3', 'TZOFFSETFROM:-0500', 'TZOFFSETTO:-0400', 'END:DAYLIGHT', 'END:VTIMEZONE',
    'BEGIN:VEVENT', 'ATTENDEE;CN="Lee, Ann";ROLE=REQ-PARTICIPANT;PARTSTAT=NEEDS-ACTION;RSVP=TRUE:mailto:ann@example.com', 'ORGANIZER;CN=Bob:mailto:bob@example.com', 'CLASS:PUBLIC', 'DTSTART;TZID="Customized Time Zone":20240305T100000', 'DTEND;TZID="Customized Time Zone":20240305T103000',
    'RRULE:FREQ=WEEKLY;COUNT=3;BYDAY=TU', 'DTSTAMP:20240301T000000Z', 'SUMMARY;LANGUAGE=en-us:Stand-up', 'UID:040000008200E00074C5B7101A82E008', 'X-MICROSOFT-CDO-BUSYSTATUS:TENTATIVE', 'BEGIN:VALARM', 'TRIGGER:-PT15M', 'ACTION:DISPLAY', 'DESCRIPTION:Reminder', 'END:VALARM', 'END:VEVENT', 'END:VCALENDAR');
const mail = file('From: Bob <bob@example.com>', 'To: ann@example.com', 'Subject: Stand-up', 'MIME-Version: 1.0', 'Content-Type: multipart/alternative; boundary="b1"', '', '--b1', 'Content-Type: text/plain; charset=utf-8', '', 'Please come.', '--b1', 'Content-Type: text/calendar; charset=utf-8; method=REQUEST', 'Content-Transfer-Encoding: base64', '', btoa(outlook).replace(/.{76}/g, '$&\r\n'), '--b1--');
const invitation = bro.calendar.open(new TextEncoder().encode(mail)), standup = invitation.events[0];
eq([invitation.method, invitation.from, invitation.mail.subject], ['REQUEST', 'bob@example.com', 'Stand-up'], 'an invitation');
eq([standup.organizer.name, standup.attendees[0].name, standup.attendees[0].status, standup.alarms[0].before], ['Bob', 'Lee, Ann', 'needs-action', 900000], 'who and when to remind');
eq(at(bro.calendar.between(invitation, '2024-01-01', '2025-01-01', { zone: 'UTC' })), ['2024-03-05T15:00', '2024-03-12T14:00', '2024-03-19T14:00'], 'its clocks change on 10 March');
const answer = require('calendar').reply(standup, { as: 'ann@example.com', status: 'accepted' }), reply = bro.calendar.open(answer.calendar.content);
eq([reply.method, reply.events[0].attendees.map((a) => [a.address, a.status])], ['REPLY', [['ann@example.com', 'accepted']]], 'an answer to it');

// ---- Apple: whole days, every year
const apple = bro.calendar.open(file('BEGIN:VCALENDAR', 'VERSION:2.0', 'PRODID:-//Apple Inc.//macOS 14.5//EN', 'CALSCALE:GREGORIAN', 'BEGIN:VEVENT', 'CREATED:20240101T000000Z', 'UID:5E0D1B0C-1', 'DTSTART;VALUE=DATE:20240310', 'DTEND;VALUE=DATE:20240311', 'TRANSP:TRANSPARENT', 'X-APPLE-TRAVEL-ADVISORY-BEHAVIOR:AUTOMATIC', 'SUMMARY:Ann\u2019s birthday', 'RRULE:FREQ=YEARLY', 'END:VEVENT', 'END:VCALENDAR'));
const [day] = bro.calendar.between([apple, google], '2025-03-01', '2025-03-20', { zone: 'Asia/Tokyo' });
eq([day.summary, day.allDay, day.start.toISOString(), day.end - day.start], ['Ann\u2019s birthday', true, '2025-03-09T15:00:00.000Z', 86400000], 'Apple');

// ---- made here, written and opened again
const tea = bro.calendar.event({ summary: 'Tea; or not', start: '2026-03-27T15:00', duration: 'PT1H', zone: 'Europe/Paris', rule: 'FREQ=WEEKLY;COUNT=2' }), text = bro.calendar.text(tea, { name: 'Mine' });
assert(/BEGIN:VTIMEZONE/.test(text) && text.split('\r\n').every((l) => new TextEncoder().encode(l).length <= 75), 'a file: ' + text);
eq(at(bro.calendar.between(bro.calendar.open(text), '2026-03-01', '2026-05-01', { zone: 'UTC' })), ['2026-03-27T14:00', '2026-04-03T13:00'], 'the same clock after the change');

// ---- contacts: Outlook's 2.1, Apple's 3.0 and 4.0
const cards = bro.calendar.open(file('BEGIN:VCARD', 'VERSION:2.1', 'N;CHARSET=UTF-8;ENCODING=QUOTED-PRINTABLE:M=C3=BCller;Ann;;;', 'FN;CHARSET=UTF-8;ENCODING=QUOTED-PRINTABLE:Ann M=C3=BCller', 'TEL;WORK;VOICE:+49 30 1', 'EMAIL;PREF;INTERNET:ann@example.com', 'END:VCARD',
    'BEGIN:VCARD', 'VERSION:3.0', 'PRODID:-//Apple Inc.//macOS 14.5//EN', 'N:Lee;Bob;;;', 'FN:Bob Lee', 'item1.TEL;type=pref:+1 2', 'item1.X-ABLabel:_$!<Mobile>!$_', 'ADR;type=HOME:;;1 Main St;Springfield;IL;62701;USA', 'END:VCARD',
    'BEGIN:VCARD', 'VERSION:4.0', 'FN:Cy', 'BDAY:--0412', 'TEL;VALUE=uri;PREF=1;TYPE="voice,cell":tel:+33-1', 'END:VCARD')).cards;
eq(cards.map((c) => [c.name, c.version]), [['Ann M\u00fcller', '2.1'], ['Bob Lee', '3.0'], ['Cy', '4.0']], 'contacts');
eq([cards[0].parts.family, cards[0].phones[0].kinds, cards[0].emails[0].preferred], ['M\u00fcller', ['work', 'voice'], true], 'Outlook');
eq([cards[1].phones[0].label, cards[1].addresses[0].city], ['Mobile', 'Springfield'], 'Apple');
eq([cards[2].birthday, cards[2].phones[0].number, cards[2].phones[0].kinds], ['--04-12', '+33-1', ['voice', 'cell']], '4.0');
const made = bro.calendar.open(bro.calendar.text(bro.calendar.card({ name: 'Di Fo', emails: ['di@example.com'], version: '4.0' }))).cards[0];
eq([made.name, made.version, made.emails[0].address], ['Di Fo', '4.0', 'di@example.com'], 'one made here');
