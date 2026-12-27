// `bro --update-key` and `bro --publish-update` (docs/apps.md, "Updates"):
// making a key, and writing a bundle's version as a folder any web server can
// serve.

#include "engine/app_update.h"
#include "engine/update_layout.h"
#include "engine/update_list.h"
#include "util/json_in.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

namespace bro::engine {

namespace fs = std::filesystem;

namespace {

fs::path u8path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

int fail(const std::string& why) {
    std::fprintf(stderr, "bro: %s\n", why.c_str());
    return 1;
}

std::string readText(const fs::path& path) {
    std::ifstream f(path, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return f ? ss.str() : std::string();
}

bool writeText(const fs::path& path, const std::string& text) {
    const fs::path tmp = fs::path(path).concat(".new");
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << text;
        f.flush();
        if (!f) return false;
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    return !ec;
}

int makeKey(const std::string& file) {
    std::error_code ec;
    // Every copy given out takes updates by this key alone.
    if (fs::exists(u8path(file), ec)) {
        const std::string pub = publicUpdateKey(readText(u8path(file)));
        if (pub.empty()) return fail(file + " is there already, and is no update key");
        std::printf("%s\n", pub.c_str());
        return 0;
    }
    std::string priv, pub;
    if (!makeUpdateKey(priv, pub)) return fail("the system's cryptography made no key");
    if (u8path(file).has_parent_path()) fs::create_directories(u8path(file).parent_path(), ec);
    if (!writeText(u8path(file), priv + "\n")) return fail("cannot write " + file);
    fs::permissions(u8path(file), fs::perms::owner_read | fs::perms::owner_write, ec);
    std::printf("%s\n", pub.c_str());
    return 0;
}

// The version for people: the bundle's bro.json's, or its default app's.
std::string versionName(const fs::path& bundle) {
    util::JsonValue v;
    if (!util::parseJson(readText(bundle / "bro.json"), v)) return {};
    if (!v.get("version").isString() && v.get("default_app").isString()) {
        util::JsonValue app;
        if (util::parseJson(readText(bundle / u8path(v.get("default_app").string) / "bro.json"), app)) v = app;
    }
    return v.get("version").string;
}

int publish(const fs::path& root, const std::string& keyFile, const fs::path& to) {
    std::string error;
    UpdateState state;
    const fs::path versions = root / kUpdateVersionsDir;
    if (!readUpdateState(versions, state) || !state.current) return fail("no versions/state.txt: not a bundle that updates itself");
    const fs::path bundle = versions / std::to_string(state.current);
    UpdateSource source;
    if (!readUpdateSource(bundle, source, error)) return fail(error.empty() ? "the bundle's bro.json names no updates" : error);
    const std::string key = readText(u8path(keyFile));
    if (publicUpdateKey(key).empty()) return fail(keyFile + " is not an update key");
    if (publicUpdateKey(key) != source.key) return fail("the bundle names another key's updates");

    UpdateList before;
    if (const std::string there = readText(to / "update.json"); !there.empty()) {
        if (!openUpdateList(there, source, before, error)) return fail("what is published there: " + error);
        if (before.number >= state.current) return fail("version " + std::to_string(before.number) + " is published there already");
    }
    UpdateList list;
    if (!listUpdateFiles(bundle, list, error)) return fail(error);
    list.app = source.app;
    list.number = state.current;
    list.version = versionName(bundle);

    std::error_code ec;
    fs::create_directories(to / "files", ec);
    size_t packed = 0;
    std::set<std::string> kept;
    for (UpdateFile& f : list.files) {
        const std::string name = f.sha256 + ".z";
        const fs::path out = to / "files" / name;
        kept.insert(name);
        if (!fs::exists(out, ec)) {
            const fs::path tmp = fs::path(out).concat(".new");
            if (!packFile(bundle / u8path(f.path), tmp)) return fail("cannot pack " + f.path);
            fs::rename(tmp, out, ec);
            if (ec) return fail("cannot write " + name);
            ++packed;
        }
        f.packedSha256 = hashFile(out, &f.packedSize);
        if (f.packedSha256.empty()) return fail("cannot read " + name);
    }
    const std::string sealed = sealUpdateList(list, key, error);
    if (sealed.empty()) return fail(error);
    // As a copy that has the bundle's key would read it.
    UpdateList again;
    if (!openUpdateList(sealed, source, again, error)) return fail("the list made is refused: " + error);
    // The list goes last: whoever reads it finds every file it names.
    if (!writeText(to / "update.json", sealed)) return fail("cannot write update.json");
    // The former version's files stay for those still fetching it.
    for (const UpdateFile& f : before.files) kept.insert(f.sha256 + ".z");
    for (const auto& e : fs::directory_iterator(to / "files", ec)) {
        const std::u8string u = e.path().filename().u8string();
        std::error_code rec;
        if (!kept.count({u.begin(), u.end()})) fs::remove(e.path(), rec);
    }
    std::printf("published %s version %llu%s%s: %zu files, %zu new\n", list.app.c_str(),
                static_cast<unsigned long long>(list.number), list.version.empty() ? "" : " ", list.version.c_str(),
                list.files.size(), packed);
    return 0;
}

}  // namespace

int runUpdateCommand(const std::vector<std::string>& args) {
    if (args.empty()) return -1;
    if (args[0] == "--update-key" && args.size() == 2) return makeKey(args[1]);
    if (args[0] != "--publish-update" && args[0] != "--update-key") return -1;
    std::string bundle, key, to;
    bool good = args[0] == "--publish-update";
    for (size_t i = 1; good && i < args.size(); ++i) {
        if (args[i] == "--key" && i + 1 < args.size()) key = args[++i];
        else if (args[i] == "--to" && i + 1 < args.size()) to = args[++i];
        else if (bundle.empty()) bundle = args[i];
        else good = false;
    }
    if (!good || bundle.empty() || key.empty() || to.empty()) {
        std::fprintf(stderr, "usage: bro --update-key <file>\n"
                             "       bro --publish-update <bundle folder> --key <file> --to <folder to serve>\n");
        return 2;
    }
    return publish(u8path(bundle), key, u8path(to));
}

}  // namespace bro::engine
