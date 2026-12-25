#include "bronze_host/intl_names.h"

#include <algorithm>
#include <cctype>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace {

using Names = std::unordered_map<std::string_view, std::string_view>;

const Names kRegions = {
    {"001", "world"}, {"150", "Europe"}, {"419", "Latin America"},
    {"AC", "Ascension Island"}, {"AD", "Andorra"}, {"AE", "United Arab Emirates"}, {"AF", "Afghanistan"},
    {"AG", "Antigua & Barbuda"}, {"AI", "Anguilla"}, {"AL", "Albania"}, {"AM", "Armenia"}, {"AO", "Angola"},
    {"AQ", "Antarctica"}, {"AR", "Argentina"}, {"AS", "American Samoa"}, {"AT", "Austria"}, {"AU", "Australia"},
    {"AW", "Aruba"}, {"AX", "Åland Islands"}, {"AZ", "Azerbaijan"}, {"BA", "Bosnia & Herzegovina"},
    {"BB", "Barbados"}, {"BD", "Bangladesh"}, {"BE", "Belgium"}, {"BF", "Burkina Faso"}, {"BG", "Bulgaria"},
    {"BH", "Bahrain"}, {"BI", "Burundi"}, {"BJ", "Benin"}, {"BL", "St. Barthélemy"}, {"BM", "Bermuda"},
    {"BN", "Brunei"}, {"BO", "Bolivia"}, {"BQ", "Caribbean Netherlands"}, {"BR", "Brazil"}, {"BS", "Bahamas"},
    {"BT", "Bhutan"}, {"BV", "Bouvet Island"}, {"BW", "Botswana"}, {"BY", "Belarus"}, {"BZ", "Belize"},
    {"CA", "Canada"}, {"CC", "Cocos (Keeling) Islands"}, {"CD", "Congo - Kinshasa"},
    {"CF", "Central African Republic"}, {"CG", "Congo - Brazzaville"}, {"CH", "Switzerland"},
    {"CI", "Côte d’Ivoire"}, {"CK", "Cook Islands"}, {"CL", "Chile"}, {"CM", "Cameroon"}, {"CN", "China"},
    {"CO", "Colombia"}, {"CR", "Costa Rica"}, {"CU", "Cuba"}, {"CV", "Cape Verde"}, {"CW", "Curaçao"},
    {"CX", "Christmas Island"}, {"CY", "Cyprus"}, {"CZ", "Czechia"}, {"DE", "Germany"}, {"DJ", "Djibouti"},
    {"DK", "Denmark"}, {"DM", "Dominica"}, {"DO", "Dominican Republic"}, {"DZ", "Algeria"}, {"EC", "Ecuador"},
    {"EE", "Estonia"}, {"EG", "Egypt"}, {"EH", "Western Sahara"}, {"ER", "Eritrea"}, {"ES", "Spain"},
    {"ET", "Ethiopia"}, {"EU", "European Union"}, {"FI", "Finland"}, {"FJ", "Fiji"}, {"FK", "Falkland Islands"},
    {"FM", "Micronesia"}, {"FO", "Faroe Islands"}, {"FR", "France"}, {"GA", "Gabon"}, {"GB", "United Kingdom"},
    {"GD", "Grenada"}, {"GE", "Georgia"}, {"GF", "French Guiana"}, {"GG", "Guernsey"}, {"GH", "Ghana"},
    {"GI", "Gibraltar"}, {"GL", "Greenland"}, {"GM", "Gambia"}, {"GN", "Guinea"}, {"GP", "Guadeloupe"},
    {"GQ", "Equatorial Guinea"}, {"GR", "Greece"}, {"GS", "South Georgia & South Sandwich Islands"},
    {"GT", "Guatemala"}, {"GU", "Guam"}, {"GW", "Guinea-Bissau"}, {"GY", "Guyana"},
    {"HK", "Hong Kong SAR China"}, {"HM", "Heard & McDonald Islands"}, {"HN", "Honduras"}, {"HR", "Croatia"},
    {"HT", "Haiti"}, {"HU", "Hungary"}, {"ID", "Indonesia"}, {"IE", "Ireland"}, {"IL", "Israel"},
    {"IM", "Isle of Man"}, {"IN", "India"}, {"IO", "British Indian Ocean Territory"}, {"IQ", "Iraq"},
    {"IR", "Iran"}, {"IS", "Iceland"}, {"IT", "Italy"}, {"JE", "Jersey"}, {"JM", "Jamaica"}, {"JO", "Jordan"},
    {"JP", "Japan"}, {"KE", "Kenya"}, {"KG", "Kyrgyzstan"}, {"KH", "Cambodia"}, {"KI", "Kiribati"},
    {"KM", "Comoros"}, {"KN", "St. Kitts & Nevis"}, {"KP", "North Korea"}, {"KR", "South Korea"},
    {"KW", "Kuwait"}, {"KY", "Cayman Islands"}, {"KZ", "Kazakhstan"}, {"LA", "Laos"}, {"LB", "Lebanon"},
    {"LC", "St. Lucia"}, {"LI", "Liechtenstein"}, {"LK", "Sri Lanka"}, {"LR", "Liberia"}, {"LS", "Lesotho"},
    {"LT", "Lithuania"}, {"LU", "Luxembourg"}, {"LV", "Latvia"}, {"LY", "Libya"}, {"MA", "Morocco"},
    {"MC", "Monaco"}, {"MD", "Moldova"}, {"ME", "Montenegro"}, {"MF", "St. Martin"}, {"MG", "Madagascar"},
    {"MH", "Marshall Islands"}, {"MK", "North Macedonia"}, {"ML", "Mali"}, {"MM", "Myanmar (Burma)"},
    {"MN", "Mongolia"}, {"MO", "Macao SAR China"}, {"MP", "Northern Mariana Islands"}, {"MQ", "Martinique"},
    {"MR", "Mauritania"}, {"MS", "Montserrat"}, {"MT", "Malta"}, {"MU", "Mauritius"}, {"MV", "Maldives"},
    {"MW", "Malawi"}, {"MX", "Mexico"}, {"MY", "Malaysia"}, {"MZ", "Mozambique"}, {"NA", "Namibia"},
    {"NC", "New Caledonia"}, {"NE", "Niger"}, {"NF", "Norfolk Island"}, {"NG", "Nigeria"}, {"NI", "Nicaragua"},
    {"NL", "Netherlands"}, {"NO", "Norway"}, {"NP", "Nepal"}, {"NR", "Nauru"}, {"NU", "Niue"},
    {"NZ", "New Zealand"}, {"OM", "Oman"}, {"PA", "Panama"}, {"PE", "Peru"}, {"PF", "French Polynesia"},
    {"PG", "Papua New Guinea"}, {"PH", "Philippines"}, {"PK", "Pakistan"}, {"PL", "Poland"},
    {"PM", "St. Pierre & Miquelon"}, {"PN", "Pitcairn Islands"}, {"PR", "Puerto Rico"},
    {"PS", "Palestinian Territories"}, {"PT", "Portugal"}, {"PW", "Palau"}, {"PY", "Paraguay"}, {"QA", "Qatar"},
    {"RE", "Réunion"}, {"RO", "Romania"}, {"RS", "Serbia"}, {"RU", "Russia"}, {"RW", "Rwanda"},
    {"SA", "Saudi Arabia"}, {"SB", "Solomon Islands"}, {"SC", "Seychelles"}, {"SD", "Sudan"}, {"SE", "Sweden"},
    {"SG", "Singapore"}, {"SH", "St. Helena"}, {"SI", "Slovenia"}, {"SJ", "Svalbard & Jan Mayen"},
    {"SK", "Slovakia"}, {"SL", "Sierra Leone"}, {"SM", "San Marino"}, {"SN", "Senegal"}, {"SO", "Somalia"},
    {"SR", "Suriname"}, {"SS", "South Sudan"}, {"ST", "São Tomé & Príncipe"}, {"SV", "El Salvador"},
    {"SX", "Sint Maarten"}, {"SY", "Syria"}, {"SZ", "Eswatini"}, {"TC", "Turks & Caicos Islands"},
    {"TD", "Chad"}, {"TF", "French Southern Territories"}, {"TG", "Togo"}, {"TH", "Thailand"},
    {"TJ", "Tajikistan"}, {"TK", "Tokelau"}, {"TL", "Timor-Leste"}, {"TM", "Turkmenistan"}, {"TN", "Tunisia"},
    {"TO", "Tonga"}, {"TR", "Türkiye"}, {"TT", "Trinidad & Tobago"}, {"TV", "Tuvalu"}, {"TW", "Taiwan"},
    {"TZ", "Tanzania"}, {"UA", "Ukraine"}, {"UG", "Uganda"}, {"UM", "U.S. Outlying Islands"},
    {"UN", "United Nations"}, {"US", "United States"}, {"UY", "Uruguay"}, {"UZ", "Uzbekistan"},
    {"VA", "Vatican City"}, {"VC", "St. Vincent & Grenadines"}, {"VE", "Venezuela"},
    {"VG", "British Virgin Islands"}, {"VI", "U.S. Virgin Islands"}, {"VN", "Vietnam"}, {"VU", "Vanuatu"},
    {"WF", "Wallis & Futuna"}, {"WS", "Samoa"}, {"XK", "Kosovo"}, {"YE", "Yemen"}, {"YT", "Mayotte"},
    {"ZA", "South Africa"}, {"ZM", "Zambia"}, {"ZW", "Zimbabwe"}};

const Names kLanguages = {
    {"af", "Afrikaans"}, {"am", "Amharic"}, {"ar", "Arabic"}, {"ars", "Najdi Arabic"}, {"as", "Assamese"},
    {"az", "Azerbaijani"},
    {"be", "Belarusian"}, {"bg", "Bulgarian"}, {"bn", "Bangla"}, {"bo", "Tibetan"}, {"br", "Breton"},
    {"bs", "Bosnian"}, {"ca", "Catalan"}, {"co", "Corsican"}, {"cs", "Czech"}, {"cy", "Welsh"},
    {"da", "Danish"}, {"de", "German"}, {"el", "Greek"}, {"en", "English"}, {"eo", "Esperanto"},
    {"es", "Spanish"}, {"et", "Estonian"}, {"eu", "Basque"}, {"fa", "Persian"}, {"fi", "Finnish"},
    {"fil", "Filipino"}, {"fo", "Faroese"}, {"fr", "French"}, {"fy", "Western Frisian"}, {"ga", "Irish"},
    {"gd", "Scottish Gaelic"}, {"gl", "Galician"}, {"gu", "Gujarati"}, {"ha", "Hausa"}, {"haw", "Hawaiian"},
    {"he", "Hebrew"}, {"hi", "Hindi"}, {"hr", "Croatian"}, {"ht", "Haitian Creole"}, {"hu", "Hungarian"},
    {"hy", "Armenian"}, {"id", "Indonesian"}, {"ig", "Igbo"}, {"is", "Icelandic"}, {"it", "Italian"},
    {"ja", "Japanese"}, {"jv", "Javanese"}, {"ka", "Georgian"}, {"kk", "Kazakh"}, {"km", "Khmer"},
    {"kn", "Kannada"}, {"ko", "Korean"}, {"ku", "Kurdish"}, {"ky", "Kyrgyz"}, {"la", "Latin"},
    {"lb", "Luxembourgish"}, {"lo", "Lao"}, {"lt", "Lithuanian"}, {"lv", "Latvian"}, {"mg", "Malagasy"},
    {"mi", "Māori"}, {"mk", "Macedonian"}, {"ml", "Malayalam"}, {"mn", "Mongolian"}, {"mr", "Marathi"},
    {"ms", "Malay"}, {"mt", "Maltese"}, {"my", "Burmese"}, {"nb", "Norwegian Bokmål"}, {"ne", "Nepali"},
    {"nl", "Dutch"}, {"nn", "Norwegian Nynorsk"}, {"no", "Norwegian"}, {"oc", "Occitan"}, {"or", "Odia"},
    {"pa", "Punjabi"}, {"pl", "Polish"}, {"ps", "Pashto"}, {"pt", "Portuguese"}, {"rm", "Romansh"},
    {"ro", "Romanian"}, {"ru", "Russian"}, {"rw", "Kinyarwanda"}, {"sa", "Sanskrit"}, {"sd", "Sindhi"},
    {"se", "Northern Sami"}, {"si", "Sinhala"}, {"sk", "Slovak"}, {"sl", "Slovenian"}, {"so", "Somali"},
    {"sq", "Albanian"}, {"sr", "Serbian"}, {"su", "Sundanese"}, {"sv", "Swedish"}, {"sw", "Swahili"},
    {"ta", "Tamil"}, {"te", "Telugu"}, {"tg", "Tajik"}, {"th", "Thai"}, {"ti", "Tigrinya"}, {"tk", "Turkmen"},
    {"tr", "Turkish"}, {"tt", "Tatar"}, {"ug", "Uyghur"}, {"uk", "Ukrainian"}, {"ur", "Urdu"}, {"uz", "Uzbek"},
    {"vi", "Vietnamese"}, {"wo", "Wolof"}, {"xh", "Xhosa"}, {"yi", "Yiddish"}, {"yo", "Yoruba"},
    {"yue", "Cantonese"}, {"zh", "Chinese"}, {"zu", "Zulu"}};

const Names kOwn = {
    {"ar", "العربية"}, {"bg", "български"}, {"ca", "català"}, {"cs", "čeština"}, {"cy", "Cymraeg"},
    {"da", "dansk"}, {"de", "Deutsch"}, {"el", "Ελληνικά"}, {"en", "English"}, {"es", "español"},
    {"et", "eesti"}, {"eu", "euskara"}, {"fa", "فارسی"}, {"fi", "suomi"}, {"fr", "français"}, {"ga", "Gaeilge"},
    {"gl", "galego"}, {"he", "עברית"}, {"hi", "हिन्दी"}, {"hr", "hrvatski"}, {"hu", "magyar"},
    {"id", "Indonesia"}, {"is", "íslenska"}, {"it", "italiano"}, {"ja", "日本語"}, {"ko", "한국어"},
    {"lt", "lietuvių"}, {"lv", "latviešu"}, {"nb", "norsk bokmål"}, {"nl", "Nederlands"},
    {"nn", "norsk nynorsk"}, {"no", "norsk"}, {"pl", "polski"}, {"pt", "português"}, {"ro", "română"},
    {"ru", "русский"}, {"sk", "slovenčina"}, {"sl", "slovenščina"}, {"sr", "српски"}, {"sv", "svenska"},
    {"th", "ไทย"}, {"tr", "Türkçe"}, {"uk", "українська"}, {"vi", "Tiếng Việt"}, {"zh", "中文"}};

const Names kDialects = {
    {"de-AT", "Austrian German"}, {"de-CH", "Swiss High German"}, {"en-AU", "Australian English"},
    {"en-CA", "Canadian English"}, {"en-GB", "British English"}, {"en-US", "American English"},
    {"es-419", "Latin American Spanish"}, {"es-ES", "European Spanish"}, {"es-MX", "Mexican Spanish"},
    {"fr-CA", "Canadian French"}, {"fr-CH", "Swiss French"}, {"nl-BE", "Flemish"},
    {"pt-BR", "Brazilian Portuguese"}, {"pt-PT", "European Portuguese"}, {"zh-Hans", "Simplified Chinese"},
    {"zh-Hant", "Traditional Chinese"}};

const Names kScripts = {
    {"Arab", "Arabic"}, {"Armn", "Armenian"}, {"Beng", "Bangla"}, {"Cyrl", "Cyrillic"}, {"Deva", "Devanagari"},
    {"Geor", "Georgian"}, {"Grek", "Greek"}, {"Gujr", "Gujarati"}, {"Guru", "Gurmukhi"}, {"Hang", "Hangul"},
    {"Hans", "Simplified Han"}, {"Hant", "Traditional Han"}, {"Hebr", "Hebrew"}, {"Hira", "Hiragana"},
    {"Jpan", "Japanese"}, {"Kana", "Katakana"}, {"Khmr", "Khmer"}, {"Kore", "Korean"}, {"Latn", "Latin"},
    {"Taml", "Tamil"}, {"Telu", "Telugu"}, {"Thai", "Thai"}};

const Names kCurrencies = {
    {"AED", "United Arab Emirates Dirham"}, {"ARS", "Argentine Peso"}, {"AUD", "Australian Dollar"},
    {"BGN", "Bulgarian Lev"}, {"BRL", "Brazilian Real"}, {"CAD", "Canadian Dollar"}, {"CHF", "Swiss Franc"},
    {"CLP", "Chilean Peso"}, {"CNY", "Chinese Yuan"}, {"COP", "Colombian Peso"}, {"CZK", "Czech Koruna"},
    {"DKK", "Danish Krone"}, {"EGP", "Egyptian Pound"}, {"EUR", "Euro"}, {"GBP", "British Pound"},
    {"HKD", "Hong Kong Dollar"}, {"HUF", "Hungarian Forint"}, {"IDR", "Indonesian Rupiah"},
    {"ILS", "Israeli New Shekel"}, {"INR", "Indian Rupee"}, {"ISK", "Icelandic Króna"}, {"JPY", "Japanese Yen"},
    {"KRW", "South Korean Won"}, {"MXN", "Mexican Peso"}, {"MYR", "Malaysian Ringgit"},
    {"NGN", "Nigerian Naira"}, {"NOK", "Norwegian Krone"}, {"NZD", "New Zealand Dollar"},
    {"PHP", "Philippine Peso"}, {"PKR", "Pakistani Rupee"}, {"PLN", "Polish Zloty"}, {"RON", "Romanian Leu"},
    {"RUB", "Russian Ruble"}, {"SAR", "Saudi Riyal"}, {"SEK", "Swedish Krona"}, {"SGD", "Singapore Dollar"},
    {"THB", "Thai Baht"}, {"TRY", "Turkish Lira"}, {"TWD", "New Taiwan Dollar"}, {"UAH", "Ukrainian Hryvnia"},
    {"USD", "US Dollar"}, {"VND", "Vietnamese Dong"}, {"ZAR", "South African Rand"}};

std::string in(const Names& names, const std::string& code) {
    const auto it = names.find(code);
    return it == names.end() ? std::string() : std::string(it->second);
}

std::string upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string title(std::string s) {
    s = lower(std::move(s));
    if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

}  // namespace

std::string regionName(const std::string& code) { return in(kRegions, upper(code)); }
std::string scriptName(const std::string& code) { return in(kScripts, title(code)); }
std::string currencyName(const std::string& code) { return in(kCurrencies, upper(code)); }

std::string languageTagName(const std::string& tag, const std::string& reader, bool dialect) {
    std::vector<std::string> parts;
    for (size_t at = 0; at <= tag.size();) {
        const size_t end = std::min(tag.find_first_of("-_", at), tag.size());
        parts.push_back(tag.substr(at, end - at));
        at = end + 1;
    }
    const std::string language = lower(parts[0]);
    std::string script, region;
    for (size_t i = 1; i < parts.size(); ++i) {
        if (parts[i].size() == 1) break;  // extensions
        if (parts[i].size() == 4 && script.empty()) script = title(parts[i]);
        else if ((parts[i].size() == 2 || parts[i].size() == 3) && region.empty()) region = upper(parts[i]);
    }
    std::string name = language == reader ? in(kOwn, language) : std::string();
    const bool english = name.empty() || language == "en";
    if (name.empty()) name = in(kLanguages, language);
    if (name.empty()) return {};
    // The dialects' names are English ones.
    if (dialect && english) {
        if (!script.empty()) {
            if (std::string d = in(kDialects, language + "-" + script); !d.empty()) {
                name = std::move(d);
                script.clear();
            }
        } else if (std::string d = in(kDialects, language + "-" + region); !region.empty() && !d.empty()) {
            return d;
        }
    }
    std::string more;
    auto add = [&more](const std::string& named, const std::string& code) {
        if (!code.empty()) more += (more.empty() ? "" : ", ") + (named.empty() ? code : named);
    };
    add(scriptName(script), script);
    add(regionName(region), region);
    return more.empty() ? name : name + " (" + more + ")";
}

}  // namespace bro::bronze_host
