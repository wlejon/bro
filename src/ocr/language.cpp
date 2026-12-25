#include "ocr/language.h"

#include "pdf/read/object.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

namespace bro::ocr {

namespace {

using pdf::read::foldCase;
using pdf::read::fromUtf8;

struct Known {
    const char* name;
    const char* letters;   // beyond a to z
    const char* words;     // the commonest first
};
constexpr Known kKnown[] = {
    {"en", "",
     "the of and to in is that for it as was with be by on not he his but at are this have from or had an they which one you were all her she there would their we him been has when who will no more if out so "
     "up said what its about than into them can only other time new some could these two may first then do any like my now over such our man me even most made after also did many off before must well back "
     "through years much where your way down should because long each just state people those too how little good world make very year still see own work men day get here old between both life being under "
     "three never know same last another while us might great go come since against right came take used himself few house use place during without again home around small however found thought went say part "
     "once general high upon school every does got united left number course war until always away something fact water less public put think almost hand enough far took head yet government system better set "
     "told nothing night end why called find going look asked later knew point next program city business give group toward young days let room within children side social given order often national second "
     "possible several per among form important large big things face page table figure name date total price address number file edit view help open save close print search settings window text image version "
     "error message user password email phone street company order invoice amount payment account service section chapter example value result results data method model using shown based different information"},
    {"de", "\xC3\xA4\xC3\xB6\xC3\xBC\xC3\x9F",
     "der die und in den von zu das mit sich des auf f\xC3\xBCr ist im dem nicht ein eine als auch es an werden aus er hat dass sie nach wird bei einer um am sind noch wie einem \xC3\xBC"
     "ber einen so zum war haben nur "
     "oder aber vor zur bis mehr durch man sein wurde sei hatte kann gegen vom k\xC3\xB6nnen schon wenn habe seine mark ihre dann unter wir soll ich eines es jahr zwei jahren diese dieser wieder keine uhr seiner "
     "worden und will zwischen immer millionen was sagte gibt alle seit muss doch jetzt waren drei beim jahre neue neuen damit bereits da ihr seinen m\xC3\xBCssen ab ihrer ohne sondern selbst ersten nun etwa "
     "heute ihren weil ihm menschen deutschland anderen rund ihn ende jedoch zeit uns stadt geht sehr hier ganz erst berlin viel gro\xC3\x9F"
     "e kleine stra\xC3\x9F"
     "e name datum betrag rechnung seite m\xC3\xB6glich nat\xC3\xBCrlich"},
    {"fr", "\xC3\xA0\xC3\xA2\xC3\xA7\xC3\xA9\xC3\xA8\xC3\xAA\xC3\xAB\xC3\xAE\xC3\xAF\xC3\xB4\xC3\xB9\xC3\xBB\xC3\xBC\xC5\x93",
     "de la le et les des en un du une que est pour qui dans a par plus pas au sur ne se ce il sont mais comme ou si leur y dont avec cette aux ont son tout elle nous sa fait ses m\xC3\xAAme aussi "
     "bien peut ces sans deux \xC3\xAAtre ans encore apr\xC3\xA8s autres on entre tous vous ils avait \xC3\xA9tait lui o\xC3\xB9 depuis moins contre donc non sous fois ainsi avant toute faire trois ann\xC3\xA9"
     "es grand temps premi\xC3\xA8re france tr\xC3\xA8s jour peu cas vie monde pays selon alors soit partie autre groupe toujours nombre \xC3\xA9tat chez deux chaque date facture montant rue ville d\xC3\xA9j\xC3\xA0"},
    {"es", "\xC3\xA1\xC3\xA9\xC3\xAD\xC3\xB3\xC3\xBA\xC3\xBC\xC3\xB1",
     "de la que el en y a los se del las un por con no una su para es al lo como m\xC3\xA1s o pero sus le ha me si sin sobre este ya entre cuando todo esta ser son dos tambi\xC3\xA9n fue hab\xC3\xAD"
     "a era muy a\xC3\xB1os hasta desde est\xC3\xA1 mi porque qu\xC3\xA9 s\xC3\xB3lo han yo hay vez puede todos as\xC3\xAD nos ni parte tiene \xC3\xA9l uno donde bien tiempo mismo ese ahora cada e vida otro despu\xC3\xA9s te "
     "otros aunque esa eso hace otra gobierno tan durante siempre d\xC3\xAD"
     "a tanto ella tres s\xC3\xAD dijo sido gran pa\xC3\xADs seg\xC3\xBAn menos mundo a\xC3\xB1o antes estado fecha total calle n\xC3\xBAmero"},
};

bool isUpper(char32_t c) { return foldCase(c) != c; }
bool isDigit(char32_t c) { return c >= '0' && c <= '9'; }
bool isBlank(char32_t c) { return c == ' ' || c == 0; }

/// Where dictionaries are on machines, the folders within to be looked through too.
std::vector<std::filesystem::path> shelves() {
    std::vector<std::filesystem::path> out;
    const auto beneath = [&](const char* variable, const char* rest) {
        if (const char* v = std::getenv(variable); v && *v) out.push_back(std::filesystem::path(v) / rest);
    };
#ifdef _WIN32
    beneath("ProgramFiles", "LibreOffice/share/extensions");
    beneath("ProgramFiles(x86)", "LibreOffice/share/extensions");
    beneath("APPDATA", "hunspell");
#else
    out = {"/usr/share/hunspell", "/usr/share/myspell/dicts", "/usr/share/myspell", "/Library/Spelling", "/Applications/LibreOffice.app/Contents/Resources/extensions"};
    beneath("HOME", "Library/Spelling");
#endif
    return out;
}

std::string bytesOf(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream all;
    if (in) all << in.rdbuf();
    return std::move(all).str();
}

std::string stemOf(const std::filesystem::path& p) {
    const std::u8string s = p.stem().u8string();
    return std::string(s.begin(), s.end());
}

std::filesystem::path dictionaryOf(const std::string& name) {
    std::filesystem::path best;
    for (const std::filesystem::path& shelf : shelves()) {
        std::error_code ec;
        std::filesystem::recursive_directory_iterator it(shelf, std::filesystem::directory_options::skip_permission_denied, ec), end;
        for (int seen = 0; !ec && it != end && seen < 5000; it.increment(ec), ++seen) {
            const std::filesystem::path& p = it->path();
            if (p.extension() != ".dic") continue;
            const std::string stem = stemOf(p);
            if (stem.compare(0, name.size(), name) != 0 || (stem.size() > name.size() && stem[name.size()] != '_' && stem[name.size()] != '-')) continue;
            if (best.empty() || stem == "en_US" || stem == name + "_frami" || stem.size() < stemOf(best).size()) best = p;
        }
        if (!best.empty()) return best;
    }
    return best;
}

} // namespace

std::shared_ptr<const Language> Language::of(const std::string& name) {
    static std::mutex mutex;
    static std::map<std::string, std::shared_ptr<const Language>> kept;
    const std::scoped_lock lock(mutex);
    std::shared_ptr<const Language>& there = kept[name.empty() ? "en" : name];
    if (!there) there.reset(new Language(name.empty() ? "en" : name));
    return there;
}

Language::Language(const std::string& name) : letters_(U"abcdefghijklmnopqrstuvwxyz"), three_(static_cast<size_t>(kLetters) * kLetters * kLetters) {
    std::vector<std::string> names;
    std::istringstream parts(name);
    for (std::string one; std::getline(parts, one, '+');) if (!one.empty()) names.push_back(one.substr(0, one.find_first_of("-_")));
    for (const std::string& n : names)
        for (const Known& k : kKnown)
            if (n == k.name) for (const char32_t c : fromUtf8(k.letters)) if (letters_.find(c) == std::u32string::npos) letters_.push_back(c);
    for (const std::string& n : names) dictionary(n);
    for (const std::string& n : names)
        for (const Known& k : kKnown) {
            if (n != k.name) continue;
            float rank = 0;
            std::istringstream words(k.words);
            for (std::string w; words >> w; ++rank) {
                const std::u32string word = fromUtf8(w);
                learn(word, 4000 / (rank + 8));
                words_.insert(word);
            }
        }
    // Counts of threes, held up by those of twos and ones, become costs.
    const auto n = static_cast<int>(letters_.size()) + 1;
    std::vector<float> two(static_cast<size_t>(kLetters) * kLetters), one(static_cast<size_t>(kLetters));
    float all = 0;
    for (int a = 0; a < n; ++a) for (int b = 0; b < n; ++b) for (int c = 0; c < n; ++c) {
        const float v = three_[at(a, b, c)];
        two[static_cast<size_t>(b * kLetters + c)] += v;
        one[static_cast<size_t>(c)] += v;
        all += v;
    }
    std::vector<float> after(static_cast<size_t>(kLetters));
    for (int b = 0; b < n; ++b) for (int c = 0; c < n; ++c) after[static_cast<size_t>(b)] += two[static_cast<size_t>(b * kLetters + c)];
    for (int a = 0; a < n; ++a) for (int b = 0; b < n; ++b) {
        float here = 0;
        for (int c = 0; c < n; ++c) here += three_[at(a, b, c)];
        for (int c = 0; c < n; ++c) {
            const float p1 = (one[static_cast<size_t>(c)] + 1) / (all + static_cast<float>(n));
            const float p2 = (two[static_cast<size_t>(b * kLetters + c)] + 20 * p1) / (after[static_cast<size_t>(b)] + 20);
            const float p3 = (three_[at(a, b, c)] + 10 * p2) / (here + 10);
            three_[at(a, b, c)] = -std::log(std::max(p3, 1e-5f));
        }
    }
    for (size_t c = 0; c < index_.size(); ++c) index_[c] = static_cast<uint8_t>(letter(static_cast<char32_t>(c)));
    indexed_ = true;
    characters_ = letters_;
    for (const char32_t c : letters_) {
        char32_t up = c;   // the capital, by what folds to it
        for (const char32_t t : {c - 32, c - 1}) if (up == c && t != c && foldCase(t) == c) up = t;
        if (up != c) characters_.push_back(up);
    }
    characters_ += U"0123456789.,:;!?'\"()[]{}<>/\\|-_+=*&%$#@~^`";
    characters_ += U"\u2018\u2019\u201C\u201D\u2013\u2014\u2022\u2026\u20AC\u00A3\u00A7\u00A9\u00AE\u00B0\u00B1\u00D7\u00B7\u2192\uFB01\uFB02\uFB00\uFB03\uFB04";
    if (name.find("de") != std::string::npos) characters_ += U"\u201E";
    if (name.find("fr") != std::string::npos || name.find("es") != std::string::npos) characters_ += U"\u00AB\u00BB\u00BF\u00A1";
}

int Language::letter(char32_t c) const {
    if (indexed_) return c < index_.size() ? index_[c] : 0;
    const size_t at = letters_.find(foldCase(c));
    return at == std::u32string::npos || at + 1 >= static_cast<size_t>(kLetters) ? 0 : static_cast<int>(at) + 1;
}

void Language::learn(std::u32string_view word, float weight) {
    int a = 0, b = 0;
    for (const char32_t c : word) {
        const int l = letter(c);
        three_[at(a, b, l)] += weight;
        a = b;
        b = l;
    }
    three_[at(a, b, 0)] += weight;
}

void Language::dictionary(const std::string& name) {
    std::filesystem::path file = dictionaryOf(name);
    std::string text;
    if (!file.empty()) {
        text = bytesOf(file);
        std::filesystem::path rules = file;
        const std::string affixes = bytesOf(rules.replace_extension(".aff"));
        const bool utf8 = affixes.find("SET UTF-8") != std::string::npos;
        const auto decoded = [&](const std::string& s) {
            if (utf8) return fromUtf8(s);
            std::u32string out;   // the first of the ISO 8859 family
            for (const char c : s) out.push_back(static_cast<unsigned char>(c));
            return out;
        };
        std::istringstream lines(affixes);
        for (std::string line; std::getline(lines, line);) {
            std::istringstream in(line);
            std::string kind, flag, strip, add, condition;
            if (!(in >> kind >> flag >> strip >> add >> condition) || (kind != "SFX" && kind != "PFX")) continue;
            add.resize(std::min(add.find('/'), add.size()));
            if (add == "0" || add.empty()) add.clear();
            if (strip == "0") strip.clear();
            std::pair<std::u32string, std::u32string> rule{decoded(add), decoded(strip)};
            auto& to = kind == "SFX" ? suffixes_ : prefixes_;
            if (!rule.first.empty() && std::find(to.begin(), to.end(), rule) == to.end() && to.size() < 2000) to.push_back(std::move(rule));
        }
        std::istringstream in(text);
        size_t count = 0;
        for (std::string line; std::getline(in, line) && count < 1'000'000; ++count) {
            line.resize(std::min(line.find_first_of("/\t\r"), line.size()));
            if (line.empty() || (line[0] >= '0' && line[0] <= '9')) continue;
            std::u32string word = decoded(line);
            for (char32_t& c : word) c = foldCase(c);
            for (const char32_t c : word)   // the letters of a language that is not known here
                if (c >= 0xC0 && c < 0x250 && letters_.find(c) == std::u32string::npos && letters_.size() + 2 < static_cast<size_t>(kLetters) && std::none_of(std::begin(kKnown), std::end(kKnown), [&](const Known& k) { return name == k.name; })) letters_.push_back(c);
            learn(word, 0.2f);
            words_.insert(std::move(word));
        }
        complete_ = count > 5000;
        return;
    }
    if (name != "en") return;
    std::istringstream in(bytesOf("/usr/share/dict/words"));
    size_t count = 0;
    for (std::string line; std::getline(in, line) && count < 1'000'000; ++count) {
        std::u32string word = fromUtf8(line);
        for (char32_t& c : word) c = foldCase(c);
        learn(word, 0.2f);
        words_.insert(std::move(word));
    }
    complete_ = count > 5000;
}

bool Language::knows(std::u32string_view given) const {
    std::u32string word(given);
    for (char32_t& c : word) c = c == 0x2019 ? U'\'' : foldCase(c);
    if (words_.contains(word)) return true;
    if (const size_t cut = word.find('\''); cut != std::u32string::npos && cut + 3 >= word.size() && cut > 0 && words_.contains(word.substr(0, cut))) return true;
    for (const auto& [add, strip] : suffixes_)
        if (word.size() > add.size() + 1 && word.ends_with(add) && words_.contains(word.substr(0, word.size() - add.size()) + strip)) return true;
    for (const auto& [add, strip] : prefixes_)
        if (word.size() > add.size() + 1 && word.starts_with(add) && words_.contains(strip + word.substr(add.size()))) return true;
    return false;
}

float Language::cost(char32_t a, char32_t b, char32_t c) const {
    const int l = letter(c), lb = letter(b), la = lb ? letter(a) : 0;
    if (l) {
        float v = three_[at(la, lb, l)];
        const bool up = isUpper(c);
        if (isDigit(b)) v += 1.5f;
        if (b == '!' || b == '?' || b == ';') v += 4.0f;   // a space comes after these
        if (up) v += !lb ? 1.2f : isUpper(b) ? 0.3f : 4.5f;
        else if (lb && isUpper(b) && la && isUpper(a)) v += 2.5f;
        return v;
    }
    const bool blank = isBlank(b);
    if (isBlank(c)) return lb ? three_[at(la, lb, 0)] : blank ? 6.0f : 0.7f;
    if (isDigit(c)) {
        if (isDigit(b) || b == '.' || b == ',' || b == '$' || b == '-' || b == '/' || b == '(' || b == ':' || b == '#' || b == 0x20AC || b == 0xA3) return isDigit(b) ? 1.8f : 2.4f;
        return blank ? 3.2f : 5.0f;
    }
    if (c >= 0xFB00 && c <= 0xFB04) return lb ? 3.5f : 4.5f;
    switch (c) {
    case '.':
    case ',': return lb || isDigit(b) ? 2.5f : b == ')' || b == '"' || b == 0x201D ? 3.0f : 5.5f;
    case ':':
    case ';':
    case '!':
    case '?': return lb || isDigit(b) ? 4.2f : 6.0f;
    case ')':
    case ']':
    case '"':
    case 0x201D: return blank ? (c == '"' ? 4.0f : 7.0f) : 4.0f;
    case '(':
    case '[':
    case 0x201C:
    case 0x2018: return blank ? 3.8f : 5.5f;
    case '\'':
    case 0x2019: return lb ? 3.5f : 5.5f;
    case '-': return lb || isDigit(b) ? 3.6f : 4.5f;
    case '%': return isDigit(b) ? 2.5f : 7.0f;
    case '|':
    case '\\':
    case '`':
    case '~':
    case '^':
    case '{':
    case '}':
    case 0xB7: return 8.0f;
    default: return blank ? 5.0f : 6.0f;
    }
}

} // namespace bro::ocr
