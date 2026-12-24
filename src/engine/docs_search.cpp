// Search over docs/: `bro-headless --find "spatial sound"`.

#include "engine/docs_search.h"

#include "util/exe_dir.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string_view>

namespace bro::engine {
namespace {

bool nameChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$'; }

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

std::vector<std::string_view> linesOf(std::string_view s) {
    std::vector<std::string_view> out;
    while (!s.empty()) {
        const size_t n = s.find('\n');
        std::string_view l = s.substr(0, n);
        if (!l.empty() && l.back() == '\r') l.remove_suffix(1);
        out.push_back(l);
        s.remove_prefix(n == std::string_view::npos ? s.size() : n + 1);
    }
    return out;
}

/// The end of the name at the start of `s`, dots and all (`bro.eye.fit`); 0 where none is.
size_t nameEnd(std::string_view s) {
    if (s.empty() || !nameChar(s[0]) || std::isdigit(static_cast<unsigned char>(s[0]))) return 0;
    size_t i = 0;
    while (i < s.size() && (nameChar(s[i]) || (s[i] == '.' && i + 1 < s.size() && nameChar(s[i + 1])))) ++i;
    return i;
}

/// The call at the start of `s` with its arguments, or "" : `new Foo(a, b)`, `bro.eye.fit(renderFn, opts)`.
std::string_view callAt(std::string_view s) {
    const size_t from = s.starts_with("new ") ? 4 : 0;
    const size_t n = nameEnd(s.substr(from));
    if (n == 0 || from + n >= s.size() || s[from + n] != '(') return {};
    const std::string_view name = s.substr(from, n);
    if (name == "if" || name == "for" || name == "while" || name == "switch" || name == "function" || name == "return" || name == "assert") return {};
    int depth = 0;
    for (size_t i = from + n; i < s.size(); ++i) {
        if (s[i] == '(') ++depth;
        else if (s[i] == ')' && --depth == 0) return s.substr(0, i + 1);
    }
    return s.substr(0, from + n);   // its arguments go on in the next line
}

bool isRule(std::string_view s) {
    return s.size() > 3 && std::all_of(s.begin(), s.end(), [](char c) { return !std::isalnum(static_cast<unsigned char>(c)); });
}

std::string firstSentence(std::string_view text) {
    std::string out;
    for (size_t i = 0; i < text.size() && out.size() < 160; ++i) {
        const char c = text[i] == '\n' ? ' ' : text[i];
        if (c == ' ' && (out.empty() || out.back() == ' ')) continue;
        if (c == '.' && (i + 1 == text.size() || std::isspace(static_cast<unsigned char>(text[i + 1]))) &&
            !out.ends_with("e.g") && !out.ends_with("i.e") && !out.ends_with("vs")) break;
        out += c;
    }
    if (out.size() >= 160) {
        out.resize(out.rfind(' '));
        out += " ...";
    }
    return std::string(trim(out));
}

/// A comment's own words, without its marks.
std::string_view uncommented(std::string_view l) {
    l = trim(l);
    if (l.starts_with("/**")) l.remove_prefix(3);
    else if (l.starts_with("/*") || l.starts_with("//")) l.remove_prefix(2);
    else if (l.starts_with("*") && !l.starts_with("*/")) l.remove_prefix(1);
    if (const size_t end = l.rfind("*/"); end != std::string_view::npos) l = l.substr(0, end);
    return l;
}

class JsReader {
public:
    JsReader(std::string file, std::string_view source) : file_(std::move(file)), lines_(linesOf(source)) {}

    std::vector<DocsEntry> read() {
        for (size_t i = 0; i < lines_.size();) {
            const std::string_view l = trim(lines_[i]);
            if (l.starts_with("/*") || l.starts_with("//")) {
                size_t end = i;
                if (l.starts_with("/*")) while (end + 1 < lines_.size() && lines_[end].find("*/") == std::string_view::npos) ++end;
                else while (end + 1 < lines_.size() && trim(lines_[end + 1]).starts_with("//")) ++end;
                comment(i, end + 1);
                i = end + 1;
                continue;
            }
            code(i++);
        }
        return std::move(out_);
    }

private:
    void add(std::string call, std::string line, std::string text, size_t at, double worth = 1) {
        if (line.empty() || (call.empty() && line.size() < 8)) return;
        if (call.empty()) call = section_.empty() ? file_ : section_;
        out_.push_back({std::move(call), std::move(line), std::move(text), "docs/" + file_, int(at) + 1, worth});
    }

    // What is declared at line i, as it is called; "" where nothing is.
    std::string declared(size_t i) const {
        std::string_view l = trim(lines_[i]);
        for (const std::string_view skip : {"export ", "async ", "static ", "declare "})
            if (l.starts_with(skip)) l.remove_prefix(skip.size());
        const auto arguments = [](std::string_view s) {
            const size_t a = s.find('('), b = s.find(')', a);
            return a == std::string_view::npos ? std::string("()") : std::string(s.substr(a, b == std::string_view::npos ? b : b - a + 1));
        };
        if (l.starts_with("class ")) return std::string(l.substr(6, nameEnd(l.substr(6))));
        if (l.starts_with("function ")) return std::string(l.substr(9, nameEnd(l.substr(9)))) + arguments(l);
        if (l.starts_with("get ") || l.starts_with("set ")) {
            l.remove_prefix(4);
            return class_.empty() ? std::string{} : class_ + "." + std::string(l.substr(0, nameEnd(l)));
        }
        for (const std::string_view skip : {"const ", "let ", "var "})
            if (l.starts_with(skip)) l.remove_prefix(skip.size());
        const size_t n = nameEnd(l);
        if (n == 0) return {};
        const std::string name(l.substr(0, n));
        const std::string_view rest = trim(l.substr(n));
        const std::string whole = class_.empty() || name.starts_with("bro.") ? name : class_ + "." + name;
        if (rest.starts_with("=")) {
            const bool function = rest.find("function") != std::string_view::npos || rest.find("=>") != std::string_view::npos;
            return function ? whole + arguments(rest) : whole;
        }
        if (rest.starts_with("(") && (rest.ends_with("{}") || rest.ends_with("{"))) return whole + arguments(rest);
        if (rest == ";" || rest.empty()) return whole;
        return {};
    }

    void code(size_t i) {
        const std::string_view raw = lines_[i], l = trim(raw);
        if (raw.starts_with("class ")) class_ = raw.ends_with("}") ? std::string{} : std::string(raw.substr(6, nameEnd(raw.substr(6))));
        else if (raw.starts_with("}")) class_.clear();
        // `fs.statSync(path);   // { size, mtimeMs, ... }`
        const std::string_view call = callAt(l);
        const size_t remark = l.find("// ");
        if (!call.empty() && remark != std::string_view::npos && remark >= call.size())
            add(std::string(call), firstSentence(l.substr(remark + 3)), std::string(l), i, 0.8);
    }

    // A comment is read a paragraph at a time: each says what the call it begins with is, or the
    // one declared after it.
    void comment(size_t from, size_t to) {
        const bool block = trim(lines_[from]).starts_with("/*");
        size_t next = to;
        while (next < lines_.size() && trim(lines_[next]).empty()) ++next;
        const std::string after = block && next < lines_.size() ? declared(next) : std::string{};
        if (!after.empty() || (block && typedefOf(from, to))) return whole(after, from, to);

        std::string text;
        size_t began = from;
        size_t indent = 0;
        const auto end = [&] {
            if (!text.empty()) paragraph(text, began);
            text.clear();
        };
        for (size_t i = from; i < to; ++i) {
            const std::string_view raw = uncommented(lines_[i]), l = trim(raw);
            const size_t in = raw.find_first_not_of(' ');
            if (l.empty() || isRule(l)) {
                end();
                continue;
            }
            // An index's next line: a call no deeper than the last one, and what it is.
            const std::string_view call = callAt(l);
            if (!text.empty() && !call.empty() && in <= indent) end();
            if (text.empty()) {
                began = i;
                indent = in;
            }
            text += std::string(l) + "\n";
        }
        end();
    }

    bool typedefOf(size_t from, size_t to) const {
        for (size_t i = from; i < to; ++i)
            if (lines_[i].find("@typedef") != std::string_view::npos) return true;
        return false;
    }

    // A comment that is all of one thing.
    void whole(std::string call, size_t from, size_t to) {
        std::string text, said;
        bool tags = false;
        for (size_t i = from; i < to; ++i) {
            const std::string_view l = trim(uncommented(lines_[i]));
            if (isRule(l)) continue;
            if (const size_t t = l.find("@typedef"); t != std::string_view::npos) {
                std::string_view name = l.substr(l.rfind('}') == std::string_view::npos ? t + 8 : l.rfind('}') + 1);
                name = trim(name);
                if (call.empty()) call = std::string(name.substr(0, nameEnd(name)));
            }
            tags = tags || l.starts_with("@");
            if (!tags) said += std::string(l) + "\n";
            text += std::string(l) + "\n";
        }
        std::string line = firstSentence(said);
        if (!line.empty()) return add(std::move(call), std::move(line), std::move(text), from);
        add(std::move(call), firstSentence(text.substr(0, text.find("@example"))), std::move(text), from, 0.8);
    }

    void paragraph(const std::string& text, size_t at) {
        const std::string_view s = text;
        const std::string_view first = s.substr(0, s.find('\n'));
        std::string_view call = callAt(first);
        std::string_view said = s;
        if (!call.empty()) {
            said.remove_prefix(call.size());
            while (!said.empty() && (std::isspace(static_cast<unsigned char>(said[0])) || std::string_view(",-:;/").find(said[0]) != std::string_view::npos))
                said.remove_prefix(1);
            if (trim(said).empty()) return;
        } else if (first.size() + 1 == s.size() && first.size() < 70 && first.back() != '.' && first.back() != ':' && first.back() != ';' && first[0] != '@') {
            section_ = std::string(first);   // a line of its own: a heading
            return;
        }
        std::string named(call);
        // Otherwise the first of the engine's names in it.
        for (size_t i = 0; named.empty() && (i = s.find("bro.", i)) != std::string_view::npos; ++i) {
            if (i > 0 && (nameChar(s[i - 1]) || s[i - 1] == '/' || s[i - 1] == '.')) continue;
            const std::string_view c = callAt(s.substr(i));
            named = std::string(!c.empty() && c.find('\n') == std::string_view::npos ? c : s.substr(i, nameEnd(s.substr(i))));
        }
        add(std::move(named), firstSentence(said), text, at);
    }

    std::string file_;
    std::vector<std::string_view> lines_;
    std::string class_, section_;
    std::vector<DocsEntry> out_;
};

std::vector<DocsEntry> readGuide(const std::string& name, std::string_view source) {
    std::vector<DocsEntry> out;
    std::string heading = name, text;
    size_t began = 0, at = 0;
    bool fence = false;
    const auto end = [&] {
        if (!trim(text).empty()) out.push_back({heading, firstSentence(text), text, "docs/" + name, int(began) + 1});
        text.clear();
    };
    for (const std::string_view l : linesOf(source)) {
        if (l.starts_with("```")) fence = !fence;
        // A table's row that says what a call does: | `screenshot(path)` | Render the current frame to a PNG |
        if (!fence && l.starts_with("| `")) {
            const size_t close = l.find('`', 3), bar = l.find('|', close);
            const std::string_view call = close == std::string_view::npos ? std::string_view{} : callAt(l.substr(3, close - 3));
            if (!call.empty() && bar != std::string_view::npos)
                out.push_back({std::string(call), firstSentence(l.substr(bar + 1)), std::string(l), "docs/" + name, int(at) + 1});
        }
        if (!fence && l.starts_with("#")) {
            end();
            heading = std::string(trim(l.substr(l.find_first_not_of('#'))));
            began = at;
        } else if (!fence && trim(l).empty() && text.size() > 400) {
            end();
            began = at + 1;
        } else {
            text += std::string(l) + "\n";
        }
        ++at;
    }
    end();
    return out;
}

std::string stem(std::string w) {
    const auto cut = [&](std::string_view end, size_t left) {
        if (w.size() < end.size() + left || !w.ends_with(end)) return false;
        w.resize(w.size() - end.size());
        return true;
    };
    if (cut("ies", 2)) w += 'y';
    else if (!w.ends_with("ss")) cut("s", 3);
    if (cut("ing", 4) || cut("ed", 4)) {
        if (w.size() > 3 && w[w.size() - 1] == w[w.size() - 2] && !w.ends_with("ll") && !w.ends_with("ss")) w.pop_back();
    }
    if (w.size() > 4) cut("e", 4);
    return w;
}

/// The stems of a text's words, a camelCase one's parts among them.
std::vector<std::string> stems(std::string_view s) {
    std::vector<std::string> out;
    for (size_t i = 0; i < s.size();) {
        if (!std::isalnum(static_cast<unsigned char>(s[i]))) {
            ++i;
            continue;
        }
        size_t end = i;
        while (end < s.size() && std::isalnum(static_cast<unsigned char>(s[end]))) ++end;
        const std::string_view word = s.substr(i, end - i);
        std::string whole, part;
        size_t parts = 0;
        for (size_t k = 0; k < word.size(); ++k) {
            const auto c = static_cast<unsigned char>(word[k]);
            if (std::isupper(c) && k > 0 && std::islower(static_cast<unsigned char>(word[k - 1]))) {
                out.push_back(stem(part));
                part.clear();
                ++parts;
            }
            part += char(std::tolower(c));
            whole += char(std::tolower(c));
        }
        out.push_back(stem(part));
        if (parts) out.push_back(stem(whole));
        i = end;
    }
    return out;
}

/// Words that mean the same here.
const std::vector<std::vector<std::string>>& alike() {
    static const std::vector<std::vector<std::string>> kAlike = [] {
        std::vector<std::vector<std::string>> all;
        for (const char* group : {"sound audio", "picture image bitmap photo frame", "video film movie", "microphone mic", "camera webcam", "cloth clothes fabric", "file path",
                                  "read load open decode", "save write export encode", "draw paint render", "colour color", "speech voice talk tts", "transcribe transcription recognition stt", "spatial position 3d binaural hrtf pan placed", "screenshot capture grab", "click mouse pointer press",
                                  "keyboard key", "window display screen monitor", "collision contact touch hit", "physics dynamics rigid",
                                  "mesh geometry model", "delete remove", "make create new add", "measure analyse analyze audit", "timer delay timeout",
                                  "fast speed performance profile slow", "network net socket", "sprite tile", "text font", "wait settle until"})
            all.push_back(stems(group));
        return all;
    }();
    return kAlike;
}

} // namespace

std::vector<DocsEntry> readDocs(const std::string& name, const std::string& source) {
    return name.ends_with(".md") ? readGuide(name, source) : JsReader(name, source).read();
}

std::vector<DocsEntry> searchDocs(const std::vector<DocsEntry>& entries, const std::string& query, size_t most) {
    static const std::set<std::string> kSmall = {"a", "an", "the", "of", "to", "in", "on", "is", "it", "how", "do", "i", "for", "and", "or", "with", "my", "from", "bro",
                                               "take", "where", "does", "come", "some", "use", "get", "what", "can", "this", "that", "by", "at", "are"};
    // A word asked for, or in its place one like it, for less.
    std::vector<std::map<std::string, double>> asked;
    for (const std::string& w : stems(query)) {
        if (kSmall.contains(w)) continue;
        std::map<std::string, double> words{{w, 1.0}};
        for (const auto& group : alike())
            if (std::find(group.begin(), group.end(), w) != group.end())
                for (const std::string& other : group) words.try_emplace(other, 0.4);
        asked.push_back(std::move(words));
    }
    if (asked.empty()) return {};

    // BM25 over three fields: the name says most, then the line, then the rest.
    struct Counted {
        std::vector<double> hits;
        double length = 0;
    };
    std::vector<Counted> counted(entries.size());
    std::vector<double> holds(asked.size(), 0);
    double mean = 0;
    for (size_t e = 0; e < entries.size(); ++e) {
        Counted& c = counted[e];
        c.hits.assign(asked.size(), 0);
        const std::string plain = entries[e].file.substr(5);
        const std::pair<std::string_view, double> fields[] = {{entries[e].call, 4}, {entries[e].line, 2.5}, {entries[e].text, 1}, {plain, 2}};
        for (const auto& [text, weight] : fields) {
            const std::vector<std::string> words = stems(text);
            c.length += double(words.size());
            for (const std::string& w : words)
                for (size_t q = 0; q < asked.size(); ++q)
                    if (const auto it = asked[q].find(w); it != asked[q].end()) c.hits[q] += weight * it->second;
        }
        mean += c.length / double(entries.size());
        for (size_t q = 0; q < asked.size(); ++q) holds[q] += c.hits[q] > 0;
    }
    std::vector<std::pair<double, size_t>> scored;
    for (size_t e = 0; e < entries.size(); ++e) {
        double score = 0, found = 0;
        for (size_t q = 0; q < asked.size(); ++q) {
            const double n = counted[e].hits[q];
            if (n <= 0) continue;
            const double rare = std::log(1 + (double(entries.size()) - holds[q] + 0.5) / (holds[q] + 0.5));
            score += rare * n * 2.2 / (n + 1.2 * (0.4 + 0.6 * counted[e].length / mean));
            found += 1;
        }
        if (score <= 0) continue;
        score *= std::pow(found / double(asked.size()), 1.5) * entries[e].worth;
        if (entries[e].call.find('(') == std::string::npos) score *= 0.75;   // a call is what is looked for
        scored.emplace_back(score, e);
    }
    std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });

    std::vector<DocsEntry> out;
    std::set<std::string> had;
    for (const auto& [score, e] : scored) {
        if (out.size() >= most || score < scored[0].first * 0.25) break;
        // (An index and the call itself, or a guide's paragraphs, are one answer.)
        const std::string& call = entries[e].call;
        if (had.insert(call.substr(0, call.find('(')) + "|" + entries[e].file).second) out.push_back(entries[e]);
    }
    return out;
}

std::vector<DocsEntry> loadDocs() {
    namespace fs = std::filesystem;
    std::vector<DocsEntry> all;
    std::error_code ec;
    for (const std::string& base : {util::resourceDir(), util::engineResourceDir(), util::executableDir() + "/..", util::executableDir() + "/../.."}) {
        const fs::path dir = fs::path(std::u8string(base.begin(), base.end())) / "docs";
        if (base.empty() || !fs::exists(dir / "catalog.json", ec)) continue;
        std::vector<fs::path> files;
        for (const auto& f : fs::directory_iterator(dir, ec)) {
            const std::string ext = f.path().extension().string();
            if (ext == ".js" || ext == ".md") files.push_back(f.path());
        }
        std::sort(files.begin(), files.end());
        for (const fs::path& f : files) {
            std::ifstream in(f, std::ios::binary);
            const std::string source{std::istreambuf_iterator<char>(in), {}};
            std::vector<DocsEntry> some = readDocs(f.filename().string(), source);
            all.insert(all.end(), std::make_move_iterator(some.begin()), std::make_move_iterator(some.end()));
        }
        break;
    }
    return all;
}

int findInDocs(const std::string& query) {
    const std::vector<DocsEntry> docs = loadDocs();
    if (docs.empty()) return std::fprintf(stderr, "--find: there is no docs folder beside this executable\n"), 1;
    const std::vector<DocsEntry> answers = searchDocs(docs, query, 8);
    if (answers.empty()) return std::fprintf(stderr, "--find: nothing in docs/ speaks of \"%s\"\n", query.c_str()), 1;
    for (const DocsEntry& a : answers) std::printf("%s\n    %s\n    %s:%d\n", a.call.c_str(), a.line.c_str(), a.file.c_str(), a.at);
    return 0;
}

} // namespace bro::engine
