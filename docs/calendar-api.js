/**
 * =============================================================================
 * bro.calendar - calendars, invitations and contacts (.ics, .vcf)
 * =============================================================================
 *
 * Opens and saves the files that Outlook, Google and Apple write, and says when the
 * events in them take place: recurrence rules, dates left out and added, instances
 * that were moved, whole days, and time zones by name or as the file describes them.
 * In pages and Workers; paths follow the app's file access.
 *
 * An event and a contact are those of `require('calendar')` (docs/brokit-api.js),
 * which also changes them, finds free time, makes invitations and answers for
 * `mail.build`, and talks to CalDAV and CardDAV servers.
 *
 * @example
 *   const c = bro.calendar.open('team.ics');
 *   for (const x of bro.calendar.between(c, '2026-03-01', '2026-04-01', { zone: 'Europe/Paris' })) console.log(x.start, x.summary);
 *   const [soon] = bro.calendar.next(c);
 *
 * @example
 *   const tea = bro.calendar.event({ summary: 'Tea', start: '2026-03-31T15:00', duration: 'PT1H', zone: 'Europe/Paris', rule: 'FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-1' });
 *   bro.calendar.save('tea.ics', tea);
 *   bro.calendar.save('ann.vcf', bro.calendar.card({ name: 'Ann Lee', emails: ['ann@example.com'], version: '4.0' }));
 */

/**
 * @typedef {Object} CalendarFile
 * @property {string} name
 * @property {string} method - 'REQUEST', 'REPLY', 'CANCEL' and so on for an invitation or an answer to one
 * @property {Array<Object>} events - uid, summary, description, location, start, end, allDay, rule, organizer, attendees, alarms, changes
 * @property {Array<Object>} cards - name, parts, emails, phones, addresses, organization, title, birthday, photo
 * @property {string} [from] - of a mail: the sender's address
 * @property {Object} [mail] - and the mail itself, as `require('mail').parse` gives it
 */

/**
 * @typedef {Object} CalendarOccurrence
 * @property {string} summary
 * @property {string} location
 * @property {Date} start
 * @property {Date} end
 * @property {boolean} allDay - it begins and ends at midnight in `zone`
 * @property {boolean} changed - it was moved or has something of its own
 * @property {Object} event - with what holds of this one
 * @property {Object} instance - what `event.withInstance` and `withoutInstance` take
 */

/** Opens an .ics, a .vcf, or a mail that carries an invitation. @param {(string|Uint8Array|ArrayBuffer)} source - a path, bytes, or the text of the file @returns {CalendarFile} */
bro.calendar.open = function(source) {};

/**
 * What takes place between two times, in order: whatever touches them, but not the cancelled.
 * @param {(CalendarFile|Object|Array<Object>)} events - a file that was opened, an event, or a list of either
 * @param {(Date|string|number)} from - '2026-03-01' or '2026-03-01T09:00' is on the clocks of `zone`
 * @param {(Date|string|number)} to
 * @param {{zone?: string, cancelled?: boolean}} [options] - `zone`, the machine's by default, is where whole days and times without a zone are
 * @returns {Array<CalendarOccurrence>}
 */
bro.calendar.between = function(events, from, to, options) {};

/** The next ones that begin at `after`, which is now by default, or later. @param {(CalendarFile|Object|Array<Object>)} events @param {{after?: (Date|string|number), count?: number, zone?: string}} [options] - one unless `count` says more @returns {Array<CalendarOccurrence>} */
bro.calendar.next = function(events, options) {};

/** An .ics with events, or a .vcf with contacts. @param {string} path @param {(CalendarFile|Object|Array<Object>)} items @param {{name?: string, method?: string}} [options] - of an .ics */
bro.calendar.save = function(path, items, options) {};

/** The same as text. @param {(CalendarFile|Object|Array<Object>)} items @param {{name?: string, method?: string}} [options] @returns {string} */
bro.calendar.text = function(items, options) {};

/** An event. @param {{summary?: string, start: (Date|string), end?: (Date|string), duration?: (string|number), zone?: string, allDay?: boolean, rule?: (string|Object), except?: Array<*>, also?: Array<*>, location?: string, description?: string, url?: string, organizer?: *, attendees?: Array<*>, alarms?: Array<{before?: number, at?: Date}>, categories?: Array<string>, status?: string, uid?: string}} options @returns {Object} */
bro.calendar.event = function(options) {};

/** A contact. @param {{name?: string, parts?: Object, emails?: Array<*>, phones?: Array<*>, addresses?: Array<Object>, urls?: Array<*>, organization?: string, title?: string, note?: string, birthday?: string, photo?: Object, uid?: string, version?: string}} options - `version` is '3.0' or '4.0' @returns {Object} */
bro.calendar.card = function(options) {};
