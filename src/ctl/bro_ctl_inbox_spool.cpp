#include "ctl/bro_ctl_inbox_spool.h"

#include "util/json_in.h"
#include "util/json_out.h"

#include <brolink/paths.h>
#include <brolink/peer.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <sstream>
#include <thread>

namespace broctl {

namespace {

namespace fs = std::filesystem;
using bro::util::JsonOut;
using bro::util::JsonValue;
using Clock = std::chrono::steady_clock;

fs::path u8path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string pathString(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

bool readFile(const fs::path& p, std::string& out) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

bool atomicWriteFile(const fs::path& dst, const std::string& bytes) {
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    const fs::path tmp = u8path(pathString(dst) + ".tmp." + std::to_string(brolink::current_pid()));
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        o.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!o) {
            fs::remove(tmp, ec);
            return false;
        }
    }
    fs::rename(tmp, dst, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

bool validName(const std::string& name) {
    return !name.empty() && name != "." && name != ".." && name.find('/') == std::string::npos &&
           name.find('\\') == std::string::npos && name.find("..") == std::string::npos &&
           name.find('\0') == std::string::npos;
}

struct SpoolArgs {
    std::vector<std::string> pos;
    std::vector<std::pair<std::string, std::string>> opts;
    bool has(const std::string& k) const {
        for (auto& [n, v] : opts)
            if (n == k) return true;
        return false;
    }
    std::string get(const std::string& k, const std::string& fallback = {}) const {
        for (auto& [n, v] : opts)
            if (n == k) return v;
        return fallback;
    }
    std::vector<std::string> all(const std::string& k) const {
        std::vector<std::string> out;
        for (auto& [n, v] : opts)
            if (n == k) out.push_back(v);
        return out;
    }
};

SpoolArgs parseSpoolArgs(const std::vector<std::string>& in, size_t from, const std::set<std::string>& valued) {
    SpoolArgs a;
    for (size_t i = from; i < in.size(); ++i) {
        const std::string& s = in[i];
        if (s.size() > 2 && s[0] == '-' && s[1] == '-') {
            const size_t eq = s.find('=');
            std::string name = s.substr(2, eq == std::string::npos ? std::string::npos : eq - 2);
            if (eq != std::string::npos) a.opts.emplace_back(name, s.substr(eq + 1));
            else if (valued.count(name) && i + 1 < in.size()) a.opts.emplace_back(name, in[++i]);
            else a.opts.emplace_back(name, "true");
        } else {
            a.pos.push_back(s);
        }
    }
    return a;
}

bool enqueueOutbox(const std::string& dir, const std::string& jsonLine) {
    static std::atomic<uint64_t> serial{0};
    char name[96];
    std::snprintf(name, sizeof name, "%016llu-%llu-%06llu.json",
                  static_cast<unsigned long long>(brolink::unix_time_ms()),
                  static_cast<unsigned long long>(brolink::current_pid()),
                  static_cast<unsigned long long>(++serial));
    return atomicWriteFile(u8path(dir) / "outbox" / name, jsonLine + "\n");
}

std::vector<fs::path> sortedJsonFiles(const fs::path& dir) {
    std::vector<fs::path> out;
    std::error_code ec;
    if (!fs::exists(dir, ec)) return out;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_regular_file(ec)) continue;
        if (e.path().extension() == ".json") out.push_back(e.path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

int runTake(const std::vector<std::string>& in, const std::string& runtimeDir) {
    const SpoolArgs a = parseSpoolArgs(in, 2, {"wait", "dir"});
    if (a.pos.empty() || !validName(a.pos[0])) {
        std::fprintf(stderr, "usage: bro-ctl inbox take NAME [--wait SECS] [--dir DIR]\n");
        return 2;
    }
    const std::string& name = a.pos[0];
    const std::string dir = a.get("dir", pathString(u8path(runtimeDir) / "inbox" / u8path(name)));
    const double waitS = std::atof(a.get("wait", "300").c_str());
    const auto deadline = Clock::now() + std::chrono::milliseconds(static_cast<int64_t>(std::max(0.0, waitS) * 1000.0));

    const fs::path pendingDir = u8path(dir) / "pending";
    const fs::path takenDir = u8path(dir) / "taken";
    std::error_code ec;
    fs::create_directories(takenDir, ec);

    for (;;) {
        for (const fs::path& src : sortedJsonFiles(pendingDir)) {
            const fs::path dst = takenDir / src.filename();
            fs::rename(src, dst, ec);
            if (ec) continue;  // another waiter won the rename
            std::string payload;
            if (!readFile(dst, payload)) continue;
            while (!payload.empty() && (payload.back() == '\n' || payload.back() == '\r')) payload.pop_back();
            JsonValue v;
            if (bro::util::parseJson(payload, v, nullptr) && v.isObject() && v.get("type").string == "request") {
                const std::string id = v.get("id").string;
                if (!id.empty()) {
                    JsonOut rd;
                    rd.beginObject();
                    rd.key("id").string(id);
                    rd.key("read").boolean(true);
                    rd.endObject();
                    enqueueOutbox(dir, rd.take());
                }
            }
            std::fwrite(payload.data(), 1, payload.size(), stdout);
            std::fputc('\n', stdout);
            std::fflush(stdout);
            return 0;
        }
        if (Clock::now() >= deadline) return 3;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

int runRespond(const std::vector<std::string>& in, const std::string& runtimeDir) {
    const SpoolArgs a = parseSpoolArgs(in, 2, {"file", "dir"});
    if (a.pos.size() < 2 || !validName(a.pos[0])) {
        std::fprintf(stderr, "usage: bro-ctl inbox respond NAME ID TEXT... [--file PATH]... "
                             "[--progress] [--failed] [--dir DIR]   (TEXT - reads stdin)\n");
        return 2;
    }
    const std::string& name = a.pos[0];
    const std::string& id = a.pos[1];
    std::string text;
    for (size_t i = 2; i < a.pos.size(); ++i) text += (i > 2 ? " " : "") + a.pos[i];
    if (text == "-") {
        std::stringstream ss;
        ss << std::cin.rdbuf();
        text = ss.str();
    }
    const std::string dir = a.get("dir", pathString(u8path(runtimeDir) / "inbox" / u8path(name)));

    JsonOut j;
    j.beginObject();
    j.key("id").string(id);
    if (a.has("progress")) {
        j.key("progress").string(text);
    } else if (a.has("failed")) {
        j.key("error").string(text);
    } else {
        j.key("text").string(text);
        const auto files = a.all("file");
        if (!files.empty()) {
            j.key("files").beginArray();
            std::error_code ec;
            for (const std::string& f : files) j.string(pathString(fs::absolute(u8path(f), ec)));
            j.endArray();
        }
    }
    j.endObject();

    if (!enqueueOutbox(dir, j.take())) {
        std::fprintf(stderr, "bro-ctl: cannot write to spool outbox in %s\n", dir.c_str());
        return 1;
    }
    return 0;
}

}  // namespace

bool spoolWritePending(const std::string& dir, uint64_t seq, const std::string& id, const std::string& jsonLine) {
    char prefix[32];
    std::snprintf(prefix, sizeof prefix, "%012llu-", static_cast<unsigned long long>(seq));
    return atomicWriteFile(u8path(dir) / "pending" / (std::string(prefix) + id + ".json"), jsonLine + "\n");
}

void spoolDrainOutbox(const std::string& dir, const std::function<void(const std::string&)>& onLine) {
    const fs::path outboxDir = u8path(dir) / "outbox";
    for (const fs::path& p : sortedJsonFiles(outboxDir)) {
        std::string content;
        const bool ok = readFile(p, content);
        std::error_code ec;
        fs::remove(p, ec);
        if (!ok) continue;
        std::istringstream lines(content);
        std::string line;
        while (std::getline(lines, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) onLine(line);
        }
    }
}

bool isLocalInboxCommand(const std::vector<std::string>& args) {
    if (args.size() < 2 || args[0] != "inbox") return false;
    return args[1] == "take" || args[1] == "respond";
}

int runLocalInbox(const std::vector<std::string>& args, const std::string& runtimeDir) {
    if (args[1] == "take") return runTake(args, runtimeDir);
    return runRespond(args, runtimeDir);
}

}  // namespace broctl
