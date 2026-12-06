// `bro --init`, `bro --list-templates`, and `bro --version`: fast project
// scaffolding from system/skeletons/ without opening a window.

#include "engine/app_exe.h"
#include "engine/app_manifest.h"
#include "engine/launcher.h"
#include "util/exe_dir.h"
#include "util/json_in.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace bro::engine {

namespace fs = std::filesystem;

namespace {

fs::path u8path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string u8str(const fs::path& p) {
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
    return out;
}

void writeJsonValue(std::ostringstream& out, const util::JsonValue& v, int indent) {
    using T = util::JsonValue::Type;
    switch (v.type) {
        case T::Null:   out << "null"; break;
        case T::Bool:   out << (v.boolean ? "true" : "false"); break;
        case T::Number: {
            const long long iv = static_cast<long long>(v.number);
            if (static_cast<double>(iv) == v.number) out << iv;
            else out << v.number;
            break;
        }
        case T::String: out << jsonEscape(v.string); break;
        case T::Array: {
            if (v.array.empty()) { out << "[]"; break; }
            out << "[";
            for (size_t i = 0; i < v.array.size(); ++i) {
                if (i) out << ", ";
                writeJsonValue(out, v.array[i], indent);
            }
            out << "]";
            break;
        }
        case T::Object: {
            if (v.object.empty()) { out << "{}"; break; }
            out << "{\n";
            const std::string pad(static_cast<size_t>(indent + 4), ' ');
            const std::string closePad(static_cast<size_t>(indent), ' ');
            size_t i = 0;
            for (const auto& [k, val] : v.object) {
                out << pad << jsonEscape(k) << ": ";
                writeJsonValue(out, val, indent + 4);
                if (++i < v.object.size()) out << ",";
                out << "\n";
            }
            out << closePad << "}";
            break;
        }
    }
}

struct TemplateEntry {
    std::string name;
    std::string description;
    fs::path dir;
};

fs::path skeletonsRoot() {
    std::error_code ec;
    const std::string resDirs[2] = {util::engineResourceDir(), util::resourceDir()};
    for (const std::string& base : resDirs) {
        if (base.empty()) continue;
        fs::path p = u8path(base) / "system" / "skeletons";
        if (fs::is_directory(p, ec)) return p;
        fs::path parent = u8path(base).parent_path() / "system" / "skeletons";
        if (fs::is_directory(parent, ec)) return parent;
    }
    return u8path(util::engineResourceDir()) / "system" / "skeletons";
}

fs::path findBroDts() {
    std::error_code ec;
    const std::string resDirs[2] = {util::engineResourceDir(), util::resourceDir()};
    for (const std::string& base : resDirs) {
        if (base.empty()) continue;
        const fs::path root = u8path(base);
        const fs::path candidates[3] = {
            root / "docs" / "bro.d.ts",
            root.parent_path() / "docs" / "bro.d.ts",
            root / "bro.d.ts",
        };
        for (const fs::path& c : candidates) {
            if (fs::is_regular_file(c, ec)) return c;
        }
    }
    return {};
}

std::vector<TemplateEntry> discoverTemplates() {
    std::vector<TemplateEntry> out;
    const fs::path root = skeletonsRoot();
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return out;
    for (const auto& entry : fs::directory_iterator(root, ec)) {
        if (!entry.is_directory(ec)) continue;
        const fs::path dir = entry.path();
        const fs::path manifestPath = dir / "bro.json";
        if (!fs::exists(manifestPath, ec) && !fs::exists(dir / "index.html", ec)) continue;

        TemplateEntry t;
        t.name = u8str(dir.filename());
        t.dir = dir;

        if (fs::exists(manifestPath, ec)) {
            AppDescriptor desc;
            if (parseAppManifest(u8str(manifestPath), desc) && !desc.description.empty()) {
                t.description = desc.description;
            } else {
                std::ifstream in(manifestPath);
                std::ostringstream ss;
                ss << in.rdbuf();
                util::JsonValue rootVal;
                if (util::parseJson(ss.str(), rootVal) && rootVal.isObject()) {
                    const auto& d = rootVal.get("description");
                    const auto& title = rootVal.get("title");
                    if (d.isString() && !d.string.empty()) t.description = d.string;
                    else if (title.isString() && !title.string.empty()) t.description = title.string;
                }
            }
        }
        out.push_back(std::move(t));
    }
    std::sort(out.begin(), out.end(), [](const TemplateEntry& a, const TemplateEntry& b) {
        return a.name < b.name;
    });
    return out;
}

bool updateManifestName(const fs::path& manifestPath, const std::string& appName) {
    std::ifstream in(manifestPath);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    in.close();

    util::JsonValue root;
    if (!util::parseJson(ss.str(), root) || !root.isObject()) return false;

    util::JsonValue nameVal;
    nameVal.type = util::JsonValue::Type::String;
    nameVal.string = appName;
    root.object["name"] = nameVal;
    root.object["title"] = nameVal;

    std::ostringstream out;
    writeJsonValue(out, root, 0);
    out << "\n";

    std::ofstream f(manifestPath, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    const std::string text = out.str();
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
    return f.good();
}

int initUsage() {
    std::fprintf(stderr,
        "Usage: bro --init <dir> [--template <name>]\n"
        "       bro --list-templates\n"
        "       bro --version\n");
    return 1;
}

}  // namespace

int runInitCommand(const std::vector<std::string>& args) {
    if (args.empty()) return -1;
    const std::string& cmd = args[0];

    if (cmd == "--version" || cmd == "-v") {
        std::printf("bro %s\n", engineVersion().c_str());
        return 0;
    }

    if (cmd == "--list-templates") {
        const auto templates = discoverTemplates();
        if (templates.empty()) {
            std::fprintf(stderr, "bro: no starter templates found under %s\n",
                         u8str(skeletonsRoot()).c_str());
            return 1;
        }
        for (const auto& t : templates) {
            std::printf("%s\t%s\n", t.name.c_str(), t.description.c_str());
        }
        return 0;
    }

    if (cmd != "--init") return -1;

    std::string targetDir;
    std::string templateName = "blank";
    bool explicitTemplate = false;
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        if ((a == "--template" || a == "-t" || a == "--skeleton") && i + 1 < args.size()) {
            templateName = args[++i];
            explicitTemplate = true;
        } else if (!a.empty() && a[0] == '-') {
            return initUsage();
        } else if (targetDir.empty()) {
            targetDir = a;
        } else if (!explicitTemplate) {
            templateName = a;
            explicitTemplate = true;
        } else {
            return initUsage();
        }
    }
    if (targetDir.empty()) return initUsage();

    const auto templates = discoverTemplates();
    const TemplateEntry* chosen = nullptr;
    for (const auto& t : templates) {
        if (t.name == templateName) { chosen = &t; break; }
    }
    if (!chosen) {
        std::fprintf(stderr, "bro: unknown template '%s'. Available templates:", templateName.c_str());
        for (const auto& t : templates) std::fprintf(stderr, " %s", t.name.c_str());
        std::fprintf(stderr, "\n");
        return 1;
    }

    std::error_code ec;
    fs::path dest = u8path(targetDir);
    if (fs::exists(dest, ec)) {
        if (!fs::is_directory(dest, ec) || !fs::is_empty(dest, ec)) {
            std::fprintf(stderr, "bro: '%s' already exists and is not empty\n", targetDir.c_str());
            return 1;
        }
    } else {
        fs::create_directories(dest, ec);
        if (ec) {
            std::fprintf(stderr, "bro: cannot create '%s': %s\n", targetDir.c_str(), ec.message().c_str());
            return 1;
        }
    }

    fs::copy(chosen->dir, dest, fs::copy_options::recursive, ec);
    if (ec) {
        std::fprintf(stderr, "bro: failed to copy template '%s': %s\n",
                     templateName.c_str(), ec.message().c_str());
        return 1;
    }

    fs::path normDest = fs::weakly_canonical(dest, ec);
    if (ec || !normDest.has_filename()) normDest = dest.lexically_normal();
    const std::string appName = normDest.has_filename() ? u8str(normDest.filename()) : targetDir;
    const fs::path manifestPath = dest / "bro.json";
    if (fs::exists(manifestPath, ec) && !appName.empty() && appName != "." && appName != "..") {
        updateManifestName(manifestPath, appName);
    }
    if (const fs::path dts = findBroDts(); !dts.empty()) {
        fs::copy_file(dts, dest / "bro.d.ts", fs::copy_options::overwrite_existing, ec);
    }

    std::printf("created %s (template: %s)\n", targetDir.c_str(), templateName.c_str());
    std::printf("  run:      bro %s\n", targetDir.c_str());
    std::printf("  verify:   bro-headless %s %s/tests/verify.js\n", targetDir.c_str(), targetDir.c_str());
    std::printf("  headless: bro-headless %s -e \"console.log(document.title)\"\n", targetDir.c_str());
    std::printf("  install:  bro --install %s\n", targetDir.c_str());
    return 0;
}

}  // namespace bro::engine
