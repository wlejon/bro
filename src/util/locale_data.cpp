#include "util/locale_data.h"

#include <string_view>
#include <cctype>
#include <cstring>
#include <vector>

namespace bro::util {

namespace {

// ---- names ------------------------------------------------------------------

const LocaleNames kEn = {"en",
    {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"},
    {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"},
    {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"},
    {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"},
    "AM", "PM", false, "{d} {M} {y}", "{W} {d} {M} {y}", ", "};
const LocaleNames kDe = {"de",
    {"Januar", "Februar", "März", "April", "Mai", "Juni", "Juli", "August", "September", "Oktober", "November", "Dezember"},
    {"Jan.", "Feb.", "März", "Apr.", "Mai", "Juni", "Juli", "Aug.", "Sept.", "Okt.", "Nov.", "Dez."},
    {"Sonntag", "Montag", "Dienstag", "Mittwoch", "Donnerstag", "Freitag", "Samstag"},
    {"So.", "Mo.", "Di.", "Mi.", "Do.", "Fr.", "Sa."},
    "AM", "PM", false, "{d}. {M} {y}", "{W}, {d}. {M} {y}", ", "};
const LocaleNames kFr = {"fr",
    {"janvier", "février", "mars", "avril", "mai", "juin", "juillet", "août", "septembre", "octobre", "novembre", "décembre"},
    {"janv.", "févr.", "mars", "avr.", "mai", "juin", "juil.", "août", "sept.", "oct.", "nov.", "déc."},
    {"dimanche", "lundi", "mardi", "mercredi", "jeudi", "vendredi", "samedi"},
    {"dim.", "lun.", "mar.", "mer.", "jeu.", "ven.", "sam."},
    "AM", "PM", false, "{d} {M} {y}", "{W} {d} {M} {y}", " "};
const LocaleNames kEs = {"es",
    {"enero", "febrero", "marzo", "abril", "mayo", "junio", "julio", "agosto", "septiembre", "octubre", "noviembre", "diciembre"},
    {"ene", "feb", "mar", "abr", "may", "jun", "jul", "ago", "sept", "oct", "nov", "dic"},
    {"domingo", "lunes", "martes", "miércoles", "jueves", "viernes", "sábado"},
    {"dom", "lun", "mar", "mié", "jue", "vie", "sáb"},
    "a.\u00a0m.", "p.\u00a0m.", false, "{d} de {M} de {y}", "{W}, {d} de {M} de {y}", ", "};
const LocaleNames kIt = {"it",
    {"gennaio", "febbraio", "marzo", "aprile", "maggio", "giugno", "luglio", "agosto", "settembre", "ottobre", "novembre", "dicembre"},
    {"gen", "feb", "mar", "apr", "mag", "giu", "lug", "ago", "set", "ott", "nov", "dic"},
    {"domenica", "lunedì", "martedì", "mercoledì", "giovedì", "venerdì", "sabato"},
    {"dom", "lun", "mar", "mer", "gio", "ven", "sab"},
    "AM", "PM", false, "{d} {M} {y}", "{W} {d} {M} {y}", ", "};
const LocaleNames kPt = {"pt",
    {"janeiro", "fevereiro", "março", "abril", "maio", "junho", "julho", "agosto", "setembro", "outubro", "novembro", "dezembro"},
    {"jan.", "fev.", "mar.", "abr.", "mai.", "jun.", "jul.", "ago.", "set.", "out.", "nov.", "dez."},
    {"domingo", "segunda-feira", "terça-feira", "quarta-feira", "quinta-feira", "sexta-feira", "sábado"},
    {"dom.", "seg.", "ter.", "qua.", "qui.", "sex.", "sáb."},
    "AM", "PM", false, "{d} de {M} de {y}", "{W}, {d} de {M} de {y}", ", "};
const LocaleNames kNl = {"nl",
    {"januari", "februari", "maart", "april", "mei", "juni", "juli", "augustus", "september", "oktober", "november", "december"},
    {"jan", "feb", "mrt", "apr", "mei", "jun", "jul", "aug", "sep", "okt", "nov", "dec"},
    {"zondag", "maandag", "dinsdag", "woensdag", "donderdag", "vrijdag", "zaterdag"},
    {"zo", "ma", "di", "wo", "do", "vr", "za"},
    "a.m.", "p.m.", false, "{d} {M} {y}", "{W} {d} {M} {y}", ", "};
const LocaleNames kSv = {"sv",
    {"januari", "februari", "mars", "april", "maj", "juni", "juli", "augusti", "september", "oktober", "november", "december"},
    {"jan.", "feb.", "mars", "apr.", "maj", "juni", "juli", "aug.", "sep.", "okt.", "nov.", "dec."},
    {"söndag", "måndag", "tisdag", "onsdag", "torsdag", "fredag", "lördag"},
    {"sön", "mån", "tis", "ons", "tors", "fre", "lör"},
    "fm", "em", false, "{d} {M} {y}", "{W} {d} {M} {y}", " "};
const LocaleNames kNb = {"nb",
    {"januar", "februar", "mars", "april", "mai", "juni", "juli", "august", "september", "oktober", "november", "desember"},
    {"jan.", "feb.", "mar.", "apr.", "mai", "jun.", "jul.", "aug.", "sep.", "okt.", "nov.", "des."},
    {"søndag", "mandag", "tirsdag", "onsdag", "torsdag", "fredag", "lørdag"},
    {"søn.", "man.", "tir.", "ons.", "tor.", "fre.", "lør."},
    "a.m.", "p.m.", false, "{d}. {M} {y}", "{W} {d}. {M} {y}", ", "};
const LocaleNames kDa = {"da",
    {"januar", "februar", "marts", "april", "maj", "juni", "juli", "august", "september", "oktober", "november", "december"},
    {"jan.", "feb.", "mar.", "apr.", "maj", "jun.", "jul.", "aug.", "sep.", "okt.", "nov.", "dec."},
    {"søndag", "mandag", "tirsdag", "onsdag", "torsdag", "fredag", "lørdag"},
    {"søn.", "man.", "tirs.", "ons.", "tors.", "fre.", "lør."},
    "AM", "PM", false, "{d}. {M} {y}", "{W} den {d}. {M} {y}", " "};
const LocaleNames kFi = {"fi",
    {"tammikuuta", "helmikuuta", "maaliskuuta", "huhtikuuta", "toukokuuta", "kesäkuuta", "heinäkuuta", "elokuuta",
     "syyskuuta", "lokakuuta", "marraskuuta", "joulukuuta"},
    {"tammik.", "helmik.", "maalisk.", "huhtik.", "toukok.", "kesäk.", "heinäk.", "elok.", "syysk.", "lokak.", "marrask.", "jouluk."},
    {"sunnuntai", "maanantai", "tiistai", "keskiviikko", "torstai", "perjantai", "lauantai"},
    {"su", "ma", "ti", "ke", "to", "pe", "la"},
    "ap.", "ip.", false, "{d}. {M} {y}", "{W} {d}. {M} {y}", " klo "};
const LocaleNames kPl = {"pl",
    {"stycznia", "lutego", "marca", "kwietnia", "maja", "czerwca", "lipca", "sierpnia", "września", "października", "listopada", "grudnia"},
    {"sty", "lut", "mar", "kwi", "maj", "cze", "lip", "sie", "wrz", "paź", "lis", "gru"},
    {"niedziela", "poniedziałek", "wtorek", "środa", "czwartek", "piątek", "sobota"},
    {"niedz.", "pon.", "wt.", "śr.", "czw.", "pt.", "sob."},
    "AM", "PM", false, "{d} {M} {y}", "{W}, {d} {M} {y}", ", "};
const LocaleNames kCs = {"cs",
    {"ledna", "února", "března", "dubna", "května", "června", "července", "srpna", "září", "října", "listopadu", "prosince"},
    {"led", "úno", "bře", "dub", "kvě", "čvn", "čvc", "srp", "zář", "říj", "lis", "pro"},
    {"neděle", "pondělí", "úterý", "středa", "čtvrtek", "pátek", "sobota"},
    {"ne", "po", "út", "st", "čt", "pá", "so"},
    "dop.", "odp.", false, "{d}. {M} {y}", "{W} {d}. {M} {y}", " "};
const LocaleNames kRu = {"ru",
    {"января", "февраля", "марта", "апреля", "мая", "июня", "июля", "августа", "сентября", "октября", "ноября", "декабря"},
    {"янв.", "февр.", "мар.", "апр.", "мая", "июн.", "июл.", "авг.", "сент.", "окт.", "нояб.", "дек."},
    {"воскресенье", "понедельник", "вторник", "среда", "четверг", "пятница", "суббота"},
    {"вс", "пн", "вт", "ср", "чт", "пт", "сб"},
    "AM", "PM", false, "{d} {M} {y}\u00a0г.", "{W}, {d} {M} {y}\u00a0г.", ", "};
const LocaleNames kUk = {"uk",
    {"січня", "лютого", "березня", "квітня", "травня", "червня", "липня", "серпня", "вересня", "жовтня", "листопада", "грудня"},
    {"січ.", "лют.", "бер.", "квіт.", "трав.", "черв.", "лип.", "серп.", "вер.", "жовт.", "лист.", "груд."},
    {"неділя", "понеділок", "вівторок", "середа", "четвер", "пʼятниця", "субота"},
    {"нд", "пн", "вт", "ср", "чт", "пт", "сб"},
    "дп", "пп", false, "{d} {M} {y}\u00a0р.", "{W}, {d} {M} {y}\u00a0р.", ", "};
const LocaleNames kTr = {"tr",
    {"Ocak", "Şubat", "Mart", "Nisan", "Mayıs", "Haziran", "Temmuz", "Ağustos", "Eylül", "Ekim", "Kasım", "Aralık"},
    {"Oca", "Şub", "Mar", "Nis", "May", "Haz", "Tem", "Ağu", "Eyl", "Eki", "Kas", "Ara"},
    {"Pazar", "Pazartesi", "Salı", "Çarşamba", "Perşembe", "Cuma", "Cumartesi"},
    {"Paz", "Pzt", "Sal", "Çar", "Per", "Cum", "Cmt"},
    "ÖÖ", "ÖS", false, "{d} {M} {y}", "{d} {M} {y} {W}", " "};
const LocaleNames kJa = {"ja",
    {"1月", "2月", "3月", "4月", "5月", "6月", "7月", "8月", "9月", "10月", "11月", "12月"},
    {"1月", "2月", "3月", "4月", "5月", "6月", "7月", "8月", "9月", "10月", "11月", "12月"},
    {"日曜日", "月曜日", "火曜日", "水曜日", "木曜日", "金曜日", "土曜日"},
    {"日", "月", "火", "水", "木", "金", "土"},
    "午前", "午後", true, "{y}年{M}{d}日", "{y}年{M}{d}日{W}", " "};
const LocaleNames kZh = {"zh",
    {"1月", "2月", "3月", "4月", "5月", "6月", "7月", "8月", "9月", "10月", "11月", "12月"},
    {"1月", "2月", "3月", "4月", "5月", "6月", "7月", "8月", "9月", "10月", "11月", "12月"},
    {"星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"},
    {"周日", "周一", "周二", "周三", "周四", "周五", "周六"},
    "上午", "下午", true, "{y}年{M}{d}日", "{y}年{M}{d}日{W}", " "};
const LocaleNames kKo = {"ko",
    {"1월", "2월", "3월", "4월", "5월", "6월", "7월", "8월", "9월", "10월", "11월", "12월"},
    {"1월", "2월", "3월", "4월", "5월", "6월", "7월", "8월", "9월", "10월", "11월", "12월"},
    {"일요일", "월요일", "화요일", "수요일", "목요일", "금요일", "토요일"},
    {"일", "월", "화", "수", "목", "금", "토"},
    "오전", "오후", true, "{y}년 {M} {d}일", "{y}년 {M} {d}일 {W}", " "};
const LocaleNames kHi = {"hi",
    {"जनवरी", "फ़रवरी", "मार्च", "अप्रैल", "मई", "जून", "जुलाई", "अगस्त", "सितंबर", "अक्तूबर", "नवंबर", "दिसंबर"},
    {"जन॰", "फ़र॰", "मार्च", "अप्रैल", "मई", "जून", "जुल॰", "अग॰", "सित॰", "अक्तू॰", "नव॰", "दिस॰"},
    {"रविवार", "सोमवार", "मंगलवार", "बुधवार", "गुरुवार", "शुक्रवार", "शनिवार"},
    {"रवि", "सोम", "मंगल", "बुध", "गुरु", "शुक्र", "शनि"},
    "am", "pm", false, "{d} {M} {y}", "{W}, {d} {M} {y}", ", "};

// ---- locales ----------------------------------------------------------------

#define NBSP "\u00a0"
#define NNBSP "\u202f"

// tag, decimal, group, minGrouping, indian, order, dateSep, suffix, padDay,
// padMonth, h12, padHour, timeSep, firstDay, imperial, fahrenheit, names,
// long, full. A language's first row is its default.
const LocaleData kLocales[] = {
    {"en-US", ".", ",", 1, false, 'M', "/", "", false, false, true, false, ":", 7, true, true, &kEn,
     "{M} {d}, {y}", "{W}, {M} {d}, {y}"},
    {"en-GB", ".", ",", 1, false, 'D', "/", "", true, true, false, true, ":", 1, false, false, &kEn, nullptr, nullptr},
    {"en-AU", ".", ",", 1, false, 'D', "/", "", true, true, true, false, ":", 1, false, false, &kEn, nullptr, nullptr},
    {"en-CA", ".", ",", 1, false, 'Y', "-", "", true, true, true, false, ":", 7, false, false, &kEn,
     "{M} {d}, {y}", "{W}, {M} {d}, {y}"},
    {"en-IN", ".", ",", 1, true, 'D', "/", "", false, false, true, false, ":", 7, false, false, &kEn, nullptr, nullptr},
    {"en-IE", ".", ",", 1, false, 'D', "/", "", false, false, false, true, ":", 1, false, false, &kEn, nullptr, nullptr},
    {"en-NZ", ".", ",", 1, false, 'D', "/", "", false, true, true, false, ":", 1, false, false, &kEn, nullptr, nullptr},
    {"de-DE", ",", ".", 1, false, 'D', ".", "", false, false, false, true, ":", 1, false, false, &kDe, nullptr, nullptr},
    {"de-AT", ",", NBSP, 1, false, 'D', ".", "", false, false, false, true, ":", 1, false, false, &kDe, nullptr, nullptr},
    {"de-CH", ".", "\u2019", 1, false, 'D', ".", "", false, false, false, true, ":", 1, false, false, &kDe, nullptr, nullptr},
    {"fr-FR", ",", NNBSP, 1, false, 'D', "/", "", true, true, false, true, ":", 1, false, false, &kFr, nullptr, nullptr},
    {"fr-CA", ",", NBSP, 1, false, 'Y', "-", "", true, true, false, true, ":", 7, false, false, &kFr, nullptr, nullptr},
    {"fr-CH", ".", NNBSP, 1, false, 'D', ".", "", true, true, false, true, ":", 1, false, false, &kFr, nullptr, nullptr},
    {"fr-BE", ",", NNBSP, 1, false, 'D', "/", "", false, true, false, true, ":", 1, false, false, &kFr, nullptr, nullptr},
    {"es-ES", ",", ".", 2, false, 'D', "/", "", false, false, false, false, ":", 1, false, false, &kEs, nullptr, nullptr},
    {"es-MX", ".", ",", 1, false, 'D', "/", "", false, false, true, false, ":", 7, false, false, &kEs, nullptr, nullptr},
    {"es-US", ".", ",", 1, false, 'D', "/", "", false, false, true, false, ":", 7, true, true, &kEs, nullptr, nullptr},
    {"it-IT", ",", ".", 1, false, 'D', "/", "", false, false, false, true, ":", 1, false, false, &kIt, nullptr, nullptr},
    {"pt-BR", ",", ".", 1, false, 'D', "/", "", true, true, false, true, ":", 7, false, false, &kPt, nullptr, nullptr},
    {"pt-PT", ",", NBSP, 2, false, 'D', "/", "", true, true, false, true, ":", 7, false, false, &kPt, nullptr, nullptr},
    {"nl-NL", ",", ".", 1, false, 'D', "-", "", false, false, false, true, ":", 1, false, false, &kNl, nullptr, nullptr},
    {"nl-BE", ",", ".", 1, false, 'D', "/", "", false, false, false, true, ":", 1, false, false, &kNl, nullptr, nullptr},
    {"sv-SE", ",", NBSP, 1, false, 'Y', "-", "", true, true, false, true, ":", 1, false, false, &kSv, nullptr, nullptr},
    {"nb-NO", ",", NBSP, 1, false, 'D', ".", "", false, false, false, true, ":", 1, false, false, &kNb, nullptr, nullptr},
    {"da-DK", ",", ".", 1, false, 'D', ".", "", false, false, false, true, ".", 1, false, false, &kDa, nullptr, nullptr},
    {"fi-FI", ",", NBSP, 1, false, 'D', ".", "", false, false, false, false, ".", 1, false, false, &kFi, nullptr, nullptr},
    {"pl-PL", ",", NBSP, 2, false, 'D', ".", "", false, true, false, true, ":", 1, false, false, &kPl, nullptr, nullptr},
    {"cs-CZ", ",", NBSP, 1, false, 'D', ". ", "", false, false, false, false, ":", 1, false, false, &kCs, nullptr, nullptr},
    {"ru-RU", ",", NBSP, 1, false, 'D', ".", "", true, true, false, true, ":", 1, false, false, &kRu, nullptr, nullptr},
    {"uk-UA", ",", NBSP, 1, false, 'D', ".", "", true, true, false, true, ":", 1, false, false, &kUk, nullptr, nullptr},
    {"tr-TR", ",", ".", 1, false, 'D', ".", "", true, true, false, true, ":", 1, false, false, &kTr, nullptr, nullptr},
    {"ja-JP", ".", ",", 1, false, 'Y', "/", "", false, false, false, false, ":", 7, false, false, &kJa, nullptr, nullptr},
    {"zh-CN", ".", ",", 1, false, 'Y', "/", "", false, false, false, true, ":", 1, false, false, &kZh, nullptr, nullptr},
    {"zh-TW", ".", ",", 1, false, 'Y', "/", "", false, false, true, false, ":", 7, false, false, &kZh, nullptr, nullptr},
    {"zh-HK", ".", ",", 1, false, 'D', "/", "", false, false, true, false, ":", 7, false, false, &kZh, nullptr, nullptr},
    {"ko-KR", ".", ",", 1, false, 'Y', ". ", ".", false, false, true, false, ":", 7, false, false, &kKo, nullptr, nullptr},
    {"hi-IN", ".", ",", 1, true, 'D', "/", "", false, false, true, false, ":", 7, false, false, &kHi, nullptr, nullptr},
};

// Regions whose week starts on Sunday or Saturday (CLDR weekData), measure
// in miles and pounds, or read temperature in Fahrenheit.
const char* const kSundayRegions[] = {"US", "CA", "MX", "BR", "JP", "KR", "TW", "HK", "IL", "IN", "PH", "ZA", "SA", "PE", "CO",
                                      "VE", "GT", "HN", "PA", "DO", "PR", "TH", "ID", "PK", "BD", "KE", "PT"};
const char* const kSaturdayRegions[] = {"AE", "AF", "BH", "DJ", "DZ", "EG", "IQ", "IR", "JO", "KW", "LY", "OM", "QA", "SD", "SY"};
const char* const kImperialRegions[] = {"US", "LR", "MM"};
const char* const kFahrenheitRegions[] = {"US", "BS", "BZ", "KY", "PW", "LR", "FM", "MH"};

template <size_t N>
bool inList(const char* const (&list)[N], const std::string& r) {
    for (const char* x : list) if (r == x) return true;
    return false;
}

std::vector<std::string> splitTag(const std::string& tag) {
    std::vector<std::string> parts;
    size_t s = 0;
    while (s <= tag.size()) {
        size_t e = tag.find('-', s);
        if (e == std::string::npos) e = tag.size();
        if (e > s) parts.push_back(tag.substr(s, e - s));
        s = e + 1;
    }
    return parts;
}

std::string pad2(int v, bool pad) {
    std::string s = std::to_string(v);
    return pad && v < 10 ? "0" + s : s;
}

void replaceAll(std::string& s, const std::string& from, const std::string& to) {
    for (size_t p = s.find(from); p != std::string::npos; p = s.find(from, p + to.size())) s.replace(p, from.size(), to);
}

// Drops a token a request left out, with the words joined to it.
void dropToken(std::string& p, const char* token) {
    const std::string t = token;
    // A day goes with its own mark: "April 5, 2026", "5. April 2026", "5 de abril".
    if (t == "{d}") {
        for (const char* around : {" {d},", "{d}. ", "{d} de "}) {
            const size_t at = p.find(around);
            if (at != std::string::npos) { p.erase(at, std::strlen(around)); return; }
        }
    }
    for (const char* around : {", {T}", " de {T}", " den {T}", "{T}年", "{T}년 ", "{T}日", "{T}일", " {T}", "{T} ", "{T}, ", "{T}"}) {
        std::string pat = around;
        replaceAll(pat, "{T}", t);
        size_t at = p.find(pat);
        if (at != std::string::npos) { p.erase(at, pat.size()); return; }
    }
}

} // namespace

std::string canonicalLocaleTag(const std::string& in) {
    std::string tag = in;
    for (char& c : tag) if (c == '_') c = '-';
    const size_t dot = tag.find('.');          // POSIX "en_US.UTF-8"
    if (dot != std::string::npos) tag.erase(dot);
    const size_t at = tag.find('@');
    if (at != std::string::npos) tag.erase(at);
    std::vector<std::string> parts = splitTag(tag);
    if (parts.empty() || parts[0] == "C" || parts[0] == "POSIX") return "en-US";
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        std::string p = parts[i];
        for (char& c : p) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (i > 0 && p.size() == 4) p[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(p[0])));
        else if (i > 0 && (p.size() == 2 || (p.size() == 3 && std::isdigit(static_cast<unsigned char>(p[0])))))
            for (char& c : p) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (i > 0) out += '-';
        out += p;
    }
    return out;
}

LocaleData lookupLocale(const std::string& tagIn) {
    const std::string tag = canonicalLocaleTag(tagIn);
    std::vector<std::string> parts = splitTag(tag);
    const std::string lang = parts.empty() ? "en" : parts[0];
    std::string region;
    for (size_t i = 1; i < parts.size(); ++i)
        if (parts[i].size() == 2 || (parts[i].size() == 3 && std::isdigit(static_cast<unsigned char>(parts[i][0])))) { region = parts[i]; break; }
    if (lang == "zh" && region.empty() && tag.find("Hant") != std::string::npos) region = "TW";
    if (lang == "no" || lang == "nn") return lookupLocale("nb" + (region.empty() ? std::string() : "-" + region));

    const std::string exact = lang + (region.empty() ? "" : "-" + region);
    const LocaleData* found = nullptr;
    for (const LocaleData& d : kLocales) if (exact == d.tag) { found = &d; break; }
    if (!found)
        for (const LocaleData& d : kLocales) if (std::strncmp(d.tag, lang.c_str(), lang.size()) == 0 && d.tag[lang.size()] == '-') { found = &d; break; }
    const bool known = found != nullptr;
    LocaleData out = known ? *found : kLocales[0];
    // A region the table has no row for still decides its week and measures.
    if (!region.empty() && (!known || exact != out.tag)) {
        out.firstDay = inList(kSaturdayRegions, region) ? 6 : inList(kSundayRegions, region) ? 7 : 1;
        out.imperial = inList(kImperialRegions, region);
        out.fahrenheit = inList(kFahrenheitRegions, region);
    }
    return out;
}

LocaleData applyOverrides(LocaleData d, const LocaleOverrides& o) {
    if (o.hourCycle == 12) d.h12 = true;
    if (o.hourCycle == 24) {
        if (d.h12) d.padHour = true;
        d.h12 = false;
    }
    if (o.dateOrder == 'M' || o.dateOrder == 'D' || o.dateOrder == 'Y') d.dateOrder = o.dateOrder;
    if (o.firstDay >= 1 && o.firstDay <= 7) d.firstDay = o.firstDay;
    return d;
}

std::string groupDigits(const std::string& digits, const LocaleData& d) {
    const size_t n = digits.size();
    if (n <= 3 || static_cast<int>(n) < 3 + d.minGrouping) return digits;
    std::string out;
    if (d.indianGrouping) {
        const std::string head = digits.substr(0, n - 3);
        for (size_t i = 0; i < head.size(); ++i) {
            if (i > 0 && (head.size() - i) % 2 == 0) out += d.group;
            out += head[i];
        }
        return out + d.group + digits.substr(n - 3);
    }
    for (size_t i = 0; i < n; ++i) {
        if (i > 0 && (n - i) % 3 == 0) out += d.group;
        out += digits[i];
    }
    return out;
}

std::vector<DatePart> formatDateParts(const DateFields& f, const DateRequest& rIn, const LocaleData& d) {
    DateRequest r = rIn;
    const bool anyDate = r.year || r.month || r.day || r.weekday;
    const bool anyTime = r.hour || r.minute || r.second;
    if (!anyDate && !anyTime) r.year = r.month = r.day = true;
    const LocaleNames& n = *d.names;
    const int month = f.month < 0 ? 0 : f.month > 11 ? 11 : f.month;
    const int wd = ((f.weekday % 7) + 7) % 7;

    std::vector<DatePart> out;
    auto literal = [&out](const std::string& text) {
        if (text.empty()) return;
        if (!out.empty() && std::string_view(out.back().type) == "literal") out.back().text += text;
        else out.push_back({"literal", text});
    };
    // A name's first character.
    auto letter = [](const std::string& name) {
        size_t end = name.empty() ? 0 : 1;
        while (end < name.size() && (static_cast<unsigned char>(name[end]) & 0xC0) == 0x80) ++end;
        return name.substr(0, end);
    };
    auto named = [&](char style, const char* full, const char* brief) { return style == 'l' ? std::string(full) : style == '1' ? letter(full) : std::string(brief); };
    const DatePart weekday{"weekday", named(r.weekdayStyle, n.days[wd], n.daysShort[wd])};
    const DatePart year{"year", r.twoDigitYear ? pad2(((f.year % 100) + 100) % 100, true) : std::to_string(f.year)};

    if (r.month && r.monthStyle != 'n') {
        std::string p = r.weekday ? (d.fullPattern ? d.fullPattern : n.fullPattern) : (d.longPattern ? d.longPattern : n.longPattern);
        if (!r.day) dropToken(p, "{d}");
        if (!r.year) dropToken(p, "{y}");
        for (size_t i = 0; i < p.size();) {
            const size_t at = p.find('{', i);
            literal(p.substr(i, at == std::string::npos ? at : at - i));
            if (at == std::string::npos || at + 2 >= p.size()) break;
            switch (p[at + 1]) {
            case 'W': out.push_back(weekday); break;
            case 'M': out.push_back({"month", named(r.monthStyle, n.months[month], n.monthsShort[month])}); break;
            case 'd': out.push_back({"day", pad2(f.day, r.twoDigitDay)}); break;
            case 'y': out.push_back(year); break;
            default: break;
            }
            i = at + 3;
        }
    } else if (r.year || r.month || r.day) {
        if (r.weekday) {
            out.push_back(weekday);
            literal(", ");
        }
        const DatePart m{"month", pad2(month + 1, d.padMonth || r.twoDigitMonth)}, dd{"day", pad2(f.day, d.padDay || r.twoDigitDay)};
        std::vector<DatePart> parts;
        auto add = [&](bool want, const DatePart& v) { if (want) parts.push_back(v); };
        if (d.dateOrder == 'Y') { add(r.year, year); add(r.month, m); add(r.day, dd); }
        else if (d.dateOrder == 'M') { add(r.month, m); add(r.day, dd); add(r.year, year); }
        else { add(r.day, dd); add(r.month, m); add(r.year, year); }
        for (size_t i = 0; i < parts.size(); ++i) {
            if (i) literal(d.dateSep);
            out.push_back(parts[i]);
        }
        if (r.year) literal(d.dateSuffix);
    } else if (r.weekday) {
        out.push_back(weekday);
    }

    if (anyTime) {
        if (!out.empty()) literal(n.dateTimeJoin);
        const bool h12 = r.hourCycle == 12 || (r.hourCycle == 0 && d.h12);
        const DatePart period{"dayPeriod", f.hour >= 12 ? n.pm : n.am};
        const bool withPeriod = h12 && r.hour;
        if (withPeriod && n.periodFirst) {
            out.push_back(period);
            literal(" ");
        }
        int h = f.hour;
        if (h12) { h %= 12; if (h == 0) h = 12; }
        bool first = true;
        auto field = [&](bool want, const char* type, std::string text) {
            if (!want) return;
            if (!first) literal(d.timeSep);
            first = false;
            out.push_back({type, std::move(text)});
        };
        field(r.hour, "hour", pad2(h, r.twoDigitHour || (!h12 && d.padHour)));
        field(r.minute, "minute", pad2(f.minute, r.hour || r.second));
        field(r.second, "second", pad2(f.second, r.minute));
        if (withPeriod && !n.periodFirst) {
            literal(" ");
            out.push_back(period);
        }
    }
    return out;
}

std::string formatDate(const DateFields& f, const DateRequest& r, const LocaleData& d) {
    std::string out;
    for (const DatePart& p : formatDateParts(f, r, d)) out += p.text;
    return out;
}

} // namespace bro::util
