/**
 * =============================================================================
 * bro.locale - The Viewer's Language and Region
 * =============================================================================
 *
 * The locale the viewer reads in (Preferences > Language, `locale.*` in
 * docs/settings.md): the OS's unless they choose one, with their own clock,
 * date order, first day of the week, units and temperature over it.
 *
 * It is every page's default locale: `Intl` formatters given none,
 * `toLocaleString` / `toLocaleDateString` / `toLocaleTimeString`, and
 * `navigator.language` / `navigator.languages` all use it, and in it the
 * viewer's clock and date order hold. A page that names a locale
 * (`date.toLocaleDateString('en-GB')`) gets that locale's own formats.
 * When it changes, `window` fires `languagechange`.
 *
 * Intl's formats come from built-in data for these locales: en-US, en-GB,
 * en-AU, en-CA, en-IN, en-IE, en-NZ, de-DE, de-AT, de-CH, fr-FR, fr-CA,
 * fr-CH, fr-BE, es-ES, es-MX, es-US, it-IT, pt-BR, pt-PT, nl-NL, nl-BE,
 * sv-SE, nb-NO, da-DK, fi-FI, pl-PL, cs-CZ, ru-RU, uk-UA, tr-TR, ja-JP,
 * zh-CN, zh-TW, zh-HK, ko-KR, hi-IN. Another tag uses its language's first
 * (or en-US), with its region's first day of the week and measures.
 *
 * @example
 *   hud.textContent = bro.locale.formatSpeed(car.speed);    // "97 km/h" or "60 mph"
 *   window.addEventListener('languagechange', redrawLabels);
 */

/** @namespace */
const bro_locale = {
  /**
   * The locale as a BCP 47 tag ("de-DE"). Read-only.
   * @type {string}
   */
  language: 'en-US',

  /**
   * `language`, its bare language, then the OS's other languages. Read-only.
   * @type {string[]}
   */
  languages: [],

  /**
   * The clock: `'h12'` or `'h23'`. Read-only.
   * @type {'h12'|'h23'}
   */
  hourCycle: 'h12',

  /**
   * The order a numeric date is written in. Read-only.
   * @type {'dmy'|'mdy'|'ymd'}
   */
  dateOrder: 'mdy',

  /**
   * The week's first day: 1 Monday ... 6 Saturday, 7 Sunday. Read-only.
   * @type {number}
   */
  firstDayOfWeek: 7,

  /**
   * Distances, speeds and masses: metric or imperial. Read-only.
   * @type {'metric'|'imperial'}
   */
  units: 'metric',

  /**
   * Read-only.
   * @type {'celsius'|'fahrenheit'}
   */
  temperature: 'celsius',

  /**
   * The decimal separator ("," in de-DE). Read-only.
   * @type {string}
   */
  decimal: '.',

  /**
   * The digit group separator (".", ",", a no-break space, ...). Read-only.
   * @type {string}
   */
  group: ',',

  /**
   * A temperature the viewer's way: "21 °C" or "70 °F".
   * @param {number} celsius
   * @param {number} [digits=0]
   * @returns {string}
   */
  formatTemperature(celsius, digits) {},

  /**
   * A distance the viewer's way: metres below 1 km ("850 m", "4.2 km"), or
   * feet below 1000 ("930 ft", "2.6 mi").
   * @param {number} metres
   * @param {number} [digits=1]  For km and mi.
   * @returns {string}
   */
  formatDistance(metres, digits) {},

  /**
   * A speed the viewer's way: "90 km/h" or "56 mph".
   * @param {number} metresPerSecond
   * @param {number} [digits=0]
   * @returns {string}
   */
  formatSpeed(metresPerSecond, digits) {},

  /**
   * A mass the viewer's way: "72.5 kg" or "159.8 lb".
   * @param {number} kilograms
   * @param {number} [digits=1]
   * @returns {string}
   */
  formatMass(kilograms, digits) {},
};

/** @namespace bro */
bro.locale = bro_locale;
