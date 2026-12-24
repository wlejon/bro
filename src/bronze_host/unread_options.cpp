#include "bronze_host/unread_options.h"

#include "bronze_host/scene_option_names.h"
#include "dom/css_problems.h"
#include "embed/embed.h"
#include "embed/embed_unread_options.h"
#include "util/log.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {
namespace {

namespace ev = bronze::embed;

// How many letters have to be put in, taken out, changed or swapped with the
// next to make one of the other, whatever their case.
int lettersApart(const std::string& a, const std::string& b) {
    std::vector<std::vector<int>> d(a.size() + 1, std::vector<int>(b.size() + 1));
    const auto low = [](char c) { return std::tolower(static_cast<unsigned char>(c)); };
    for (size_t i = 0; i <= a.size(); ++i) d[i][0] = int(i);
    for (size_t j = 0; j <= b.size(); ++j) d[0][j] = int(j);
    for (size_t i = 1; i <= a.size(); ++i) {
        for (size_t j = 1; j <= b.size(); ++j) {
            const bool same = low(a[i - 1]) == low(b[j - 1]);
            d[i][j] = std::min({d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + (same ? 0 : 1)});
            if (i > 1 && j > 1 && low(a[i - 1]) == low(b[j - 2]) && low(a[i - 2]) == low(b[j - 1]))
                d[i][j] = std::min(d[i][j], d[i - 2][j - 2] + 1);
        }
    }
    return d[a.size()][b.size()];
}

// "file.js:12", the script's line the call was made from; "" when there is none.
std::string callingLine() {
    const ev::GlobalValue error = ev::globalValue("Error");
    if (!error.found || !ev::isFunction(error.value)) return {};
    const ev::CallResult made = ev::construct(error.value, {});
    if (made.thrown) return {};
    const ev::Value stack = ev::getProperty(made.value, "stack");
    if (!ev::isString(stack)) return {};
    const std::string text = ev::toUtf8(stack);
    const size_t at = text.find("\n    at ");
    if (at == std::string::npos) return {};
    std::string line = text.substr(at + 8, text.find('\n', at + 1) - at - 8);
    if (const size_t open = line.rfind('('); open != std::string::npos) line = line.substr(open + 1, line.rfind(')') - open - 1);
    return line;
}

// Whether the script making the call writes `name` as a property anywhere
// (`name:`, or `name` between commas or braces), and never reads it itself
// (`it.name`): an object with something of the script's own in it, passed whole.
bool spelledOut(const std::string& line, const std::string& name) {
    static thread_local std::pair<std::string, std::string> last;
    std::string path = line.substr(0, line.rfind(':'));
    path = path.substr(0, path.rfind(':'));
    if (path.rfind("file:///", 0) == 0) path = path.substr(8);
    if (path != last.first) {
        std::ifstream in(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
        // Code with no file of its own: evaluated text, or a module inside bro,
        // whose calls are not the page's to mend.
        last = {path, in ? std::string(std::istreambuf_iterator<char>(in), {}) : std::string()};
    }
    const std::string& text = last.second;
    if (text.empty()) return path.find('/') == std::string::npos && path.find('\\') == std::string::npos;
    const auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$'; };
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    bool written = false;
    for (size_t at = text.find(name); at != std::string::npos; at = text.find(name, at + 1)) {
        size_t before = at, after = at + name.size();
        if ((before && word(text[before - 1])) || (after < text.size() && word(text[after]))) continue;
        if (before && (text[before - 1] == '\'' || text[before - 1] == '"')) --before, ++after;
        while (before && space(text[before - 1])) --before;
        while (after < text.size() && space(text[after])) ++after;
        const char b = before ? text[before - 1] : ' ', a = after < text.size() ? text[after] : ' ';
        if ((b == '{' || b == ',') && (a == ':' || a == ',' || a == '}')) written = true;
        const bool set = a == '=' && after + 1 < text.size() && text[after + 1] != '=';
        if (b == '.' && (before < 2 || text[before - 2] != '.') && !set) return false;
    }
    return written;
}

void warn(const ev::UnreadOptions& u, const std::string& name, const std::string& line) {
    const std::string* nearest = nullptr;
    int best = std::max(1, static_cast<int>(name.size()) / 3);
    std::string reads;
    for (const std::string& k : u.read) {
        // One that begins with the other is a name left short, or with its unit left off.
        const bool begins = name.size() > 2 && k.size() > 2 && lettersApart(name.substr(0, k.size()), k.substr(0, name.size())) == 0;
        if (const int apart = begins ? 1 : lettersApart(name, k); apart <= best) {
            if (apart < best || !nearest) nearest = &k;
            best = apart;
        }
        reads += (reads.empty() ? "" : ", ") + k;
    }
    const std::string hint = nearest ? "; is it '" + *nearest + "'?" : "";
    LOG_WARN("%s%s was passed '%s' and did not read it%s (it read: %s)%s%s", u.function.empty() ? "a function" : u.function.c_str(),
             u.function.empty() ? "" : "()", (u.path + name).c_str(), hint.c_str(), reads.c_str(), line.empty() ? "" : "\n    at ", line.c_str());
}

void report(const ev::UnreadOptions& u) {
    const std::string line = callingLine();
    // One function's result handed to another has more in it than that one
    // reads, and names that are nowhere in the script; options someone wrote
    // have none that are not.
    for (const std::string& name : u.unread)
        if (!spelledOut(line, name)) return;
    for (const std::string& name : u.unread) warn(u, name, line);
}

// The names `object` answers to: its prototypes' members, up to Object's.
std::set<std::string> membersOf(ev::Value object) {
    std::set<std::string> names;
    const ev::Persistent ctor(ev::globalValue("Object").value);
    const ev::Persistent list(ev::getProperty(ctor.get(), "getOwnPropertyNames"));
    const ev::Persistent up(ev::getProperty(ctor.get(), "getPrototypeOf"));
    const ev::Persistent last(ev::getProperty(ctor.get(), "prototype"));
    ev::Persistent at(object);
    for (int depth = 0; depth < 16; ++depth) {
        ev::Value arg = at.get();
        const ev::CallResult next = ev::call(up.get(), ctor.get(), std::span<const ev::Value>(&arg, 1));
        if (next.thrown || !ev::isObject(next.value) || next.value.rawBits() == last.get().rawBits()) break;
        at.set(next.value);
        arg = at.get();
        const ev::CallResult own = ev::call(list.get(), ctor.get(), std::span<const ev::Value>(&arg, 1));
        if (own.thrown) break;
        const ev::Persistent array(own.value);
        const uint32_t n = static_cast<uint32_t>(ev::toDouble(ev::getProperty(array.get(), "length")));
        for (uint32_t i = 0; i < n; ++i) names.insert(ev::toUtf8(ev::getElement(array.get(), i)));
    }
    return names;
}

// One of the names is the other in another case, or with a slip in it. Not a
// plural or a numbered one of it, which someone meant.
bool slipOf(const std::string& name, const std::string& member) {
    const int apart = lettersApart(name, member);
    if (apart == 0) return true;
    if (name.size() < 6 || apart > (name.size() > 10 ? 2 : 1)) return false;
    const std::string &longer = name.size() > member.size() ? name : member, &shorter = name.size() > member.size() ? member : name;
    return longer.size() == shorter.size() || longer.compare(0, shorter.size(), shorter) != 0;
}

// A property of a script's own on one of bro's objects does nothing there. Its
// own is often what it wants (`el.total = 0`), so only a name that all but is
// one of the object's, or that is an option of what makes it, is spoken of.
void newProperty(ev::Value object, std::string_view key) {
    static thread_local bool busy = false;
    const std::string name(key);
    if (busy || name.size() < 3 || name[0] == '_' || name[0] == '$') return;
    busy = true;
    struct Done {
        ~Done() { busy = false; }
    } done;
    const ev::Persistent it(object);
    const std::set<std::string> members = membersOf(it.get());
    if (members.count(name)) return;
    const ev::Value ctorV = ev::getProperty(it.get(), "constructor");
    const std::string cls = ev::isObject(ctorV) || ev::isFunction(ctorV) ? ev::toUtf8(ev::getProperty(ctorV, "name")) : std::string();

    std::string hint;
    std::string setter = "set" + name;
    setter[3] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    if (members.count(setter)) hint = "; call " + setter + "()";
    if (hint.empty() && members.count("worldAnchor") && isSurfaceOptionName(name))
        hint = "; it is an option of what makes the node, and is read only then";
    if (hint.empty()) {
        const std::string* nearest = nullptr;
        for (const std::string& m : members)
            if (slipOf(name, m) && (!nearest || lettersApart(name, m) < lettersApart(name, *nearest))) nearest = &m;
        if (!nearest) return;
        hint = "; is it '" + *nearest + "'?";
    }
    static std::mutex mu;
    static auto* told = new std::set<std::string>();
    {
        std::lock_guard lock(mu);
        if (!told->insert(cls + "." + name).second) return;
    }
    const std::string line = callingLine();
    LOG_WARN("%s has no '%s': setting it does nothing%s%s%s", cls.empty() ? "this object" : cls.c_str(), name.c_str(), hint.c_str(),
             line.empty() ? "" : "\n    at ", line.c_str());
}

}  // namespace

void warnOfUnreadOptions() {
    if (const char* v = std::getenv("BRO_UNREAD_OPTIONS"); v && std::strcmp(v, "0") == 0) return;
    ev::setUnreadOptionHandler(report);
    ev::setNewHostPropertyHandler(newProperty);
    dom::warnOfCssProblems(callingLine);
}

}  // namespace bro::bronze_host
