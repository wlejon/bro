// The Language settings panel (system/settings/language.html): the locale
// every page formats in (Intl, toLocaleString, navigator.language), the OS's
// unless chosen, and the viewer's own clock, date order, first day of the
// week, units and temperature over it (engine/locale_prefs.h).
(function() {
    var UI = PanelUI, el = UI.el;
    var LP = PanelTabs.create({
        resetAll: { label: 'Reset all language and region…', what: 'every language and region setting', prefixes: ['locale'], id: 'reset-locale' }
    });
    window.LanguagePanel = LP;

    var LOCALES = [
        ['', 'As the system'],
        ['en-US', 'English (United States)'], ['en-GB', 'English (United Kingdom)'], ['en-AU', 'English (Australia)'],
        ['en-CA', 'English (Canada)'], ['en-IN', 'English (India)'], ['en-IE', 'English (Ireland)'], ['en-NZ', 'English (New Zealand)'],
        ['de-DE', 'Deutsch (Deutschland)'], ['de-AT', 'Deutsch (Österreich)'], ['de-CH', 'Deutsch (Schweiz)'],
        ['fr-FR', 'Français (France)'], ['fr-CA', 'Français (Canada)'], ['fr-BE', 'Français (Belgique)'], ['fr-CH', 'Français (Suisse)'],
        ['es-ES', 'Español (España)'], ['es-MX', 'Español (México)'], ['es-US', 'Español (Estados Unidos)'],
        ['it-IT', 'Italiano'], ['pt-BR', 'Português (Brasil)'], ['pt-PT', 'Português (Portugal)'],
        ['nl-NL', 'Nederlands (Nederland)'], ['nl-BE', 'Nederlands (België)'],
        ['sv-SE', 'Svenska'], ['nb-NO', 'Norsk bokmål'], ['da-DK', 'Dansk'], ['fi-FI', 'Suomi'],
        ['pl-PL', 'Polski'], ['cs-CZ', 'Čeština'], ['ru-RU', 'Русский'], ['uk-UA', 'Українська'], ['tr-TR', 'Türkçe'],
        ['ja-JP', '日本語'], ['zh-CN', '中文（中国）'], ['zh-TW', '中文（台灣）'], ['zh-HK', '中文（香港）'], ['ko-KR', '한국어'],
        ['hi-IN', 'हिन्दी']
    ];

    var tab = LP.addTab('region', 'Language and region', { what: 'language and region settings', resets: function() { return ['locale']; } });
    (function() {
        var g = LP.group(tab.page, { title: 'Language and region',
            hint: 'How every app writes numbers, dates and times, and the language it is told you prefer.' });
        UI.select(LP.row(g.body, 'Region'), { key: 'locale.language', options: LOCALES, width: 260 }).el.id = 'locale-language';

        var f = LP.group(tab.page, { title: 'Formats', hint: 'Your own way, over the region\'s.' });
        UI.seg(LP.row(f.body, 'Clock'), { key: 'locale.hourCycle',
            options: [['auto', "The region's"], ['12', '12-hour'], ['24', '24-hour']] }).el.id = 'locale-clock';
        UI.seg(LP.row(f.body, 'Dates'), { key: 'locale.dateOrder',
            options: [['auto', "The region's"], ['dmy', 'Day month year'], ['mdy', 'Month day year'], ['ymd', 'Year month day']] }).el.id = 'locale-dates';
        UI.seg(LP.row(f.body, 'Week starts'), { key: 'locale.firstDay',
            options: [['auto', "The region's"], ['monday', 'Monday'], ['saturday', 'Saturday'], ['sunday', 'Sunday']] }).el.id = 'locale-week';
        UI.seg(LP.row(f.body, 'Measures'), { key: 'locale.units',
            options: [['auto', "The region's"], ['metric', 'Metric'], ['imperial', 'Imperial']] }).el.id = 'locale-units';
        UI.seg(LP.row(f.body, 'Temperature'), { key: 'locale.temperature',
            options: [['auto', "The region's"], ['celsius', 'Celsius'], ['fahrenheit', 'Fahrenheit']] }).el.id = 'locale-temperature';

        var sg = LP.group(tab.page, { title: 'Sample' });
        var s = el('div', 'sample', sg.body);
        s.id = 'locale-sample';
        var rows = {};
        [['date', 'Date'], ['long', 'Long date'], ['time', 'Time'], ['number', 'Number'], ['measures', 'Measures']].forEach(function(r) {
            var d = el('div', null, s);
            el('span', 'k', d, r[1]);
            rows[r[0]] = el('span', null, d);
        });
        var when = new Date(2026, 11, 16, 13, 5, 9);
        function draw() {
            rows.date.textContent = when.toLocaleDateString();
            rows.long.textContent = when.toLocaleDateString(undefined, { weekday: 'long', year: 'numeric', month: 'long', day: 'numeric' });
            rows.time.textContent = when.toLocaleTimeString();
            rows.number.textContent = (1234567.891).toLocaleString();
            var L = bro.locale;
            rows.measures.textContent = L.formatDistance(4200) + ', ' + L.formatTemperature(21) + ', ' + L.formatSpeed(25) + ', ' + L.formatMass(72.5);
        }
        UI.onRefresh(draw);
        window.addEventListener('languagechange', draw);
    })();
})();
