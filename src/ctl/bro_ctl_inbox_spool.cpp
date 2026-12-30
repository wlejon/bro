#include "ctl/bro_ctl_inbox_spool.h"

#include "util/json_in.h"
#include "util/json_out.h"

#include <brolink/paths.h>
#include <brolink/peer.h>
#include <brolink/stream.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <set>
#include <sstream>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace broctl {

namespace {

namespace fs = std::filesystem;
using bro::util::JsonOut;
using bro::util::JsonValue;
using Clock = std::chrono::steady_clock;

constexpr int64_t kServeAliveMaxAgeMs = 4500;
constexpr double kMaxFiniteWaitSeconds = 1e9;  // >31 years treated as infinite (avoids time_point overflow)

std::atomic<bool> g_takeStop{false};

extern "C" void onTakeStop(int) { g_takeStop.store(true, std::memory_order_release); }

void catchTakeStopSignals() {
    g_takeStop.store(false, std::memory_order_release);
#if defined(_WIN32)
    std::signal(SIGINT, onTakeStop);
    std::signal(SIGTERM, onTakeStop);
#else
    struct sigaction sa{};
    sa.sa_handler = onTakeStop;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
#endif
}

fs::path u8path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string pathString(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

bool readFile(const fs::path& p, std::string& out) {
#if defined(_WIN32)
    // Open with FILE_SHARE_DELETE so concurrent atomic renames on Windows never hit sharing violations.
    const std::wstring wp = p.wstring();
    HANDLE h = ::CreateFileW(wp.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    out.clear();
    char buf[4096];
    DWORD got = 0;
    bool ok = true;
    for (;;) {
        if (!::ReadFile(h, buf, sizeof buf, &got, nullptr)) {
            ok = false;
            break;
        }
        if (got == 0) break;
        out.append(buf, got);
    }
    ::CloseHandle(h);
    return ok;
#else
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
#endif
}

bool atomicWriteFile(const fs::path& dst, const std::string& bytes) {
    static std::atomic<uint64_t> tmpSeq{0};
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    const fs::path tmp = u8path(pathString(dst) + ".tmp." + std::to_string(brolink::current_pid()) + "." +
                                std::to_string(++tmpSeq));
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        o.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!o) {
            fs::remove(tmp, ec);
            return false;
        }
    }
#if defined(_WIN32)
    const std::wstring wsrc = tmp.wstring();
    const std::wstring wdst = dst.wstring();
    for (int attempt = 0; attempt < 6; ++attempt) {
        if (::MoveFileExW(wsrc.c_str(), wdst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
        const DWORD err = ::GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    fs::remove(tmp, ec);
    return false;
#else
    fs::rename(tmp, dst, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
#endif
}

bool processAlive(uint64_t pid) {
    if (pid == 0) return false;
#if defined(_WIN32)
    if (pid > static_cast<uint64_t>(std::numeric_limits<DWORD>::max())) return false;
    HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h) return ::GetLastError() == ERROR_ACCESS_DENIED;
    DWORD code = 0;
    const bool alive = ::GetExitCodeProcess(h, &code) != 0 && code == STILL_ACTIVE;
    ::CloseHandle(h);
    return alive;
#else
    if (pid > static_cast<uint64_t>(std::numeric_limits<pid_t>::max())) return false;
    if (::kill(static_cast<pid_t>(pid), 0) == 0) return true;
    return errno == EPERM;
#endif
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

bool readServeAlive(const std::string& dir, uint64_t& pidOut, int64_t& tsOut, std::string& targetOut) {
    std::string text;
    if (!readFile(u8path(dir) / "serve.alive", text)) return false;
    JsonValue v;
    if (!bro::util::parseJson(text, v, nullptr) || !v.isObject()) return false;
    const JsonValue* p = v.find("pid");
    const JsonValue* t = v.find("ts");
    if (!p || !t || p->type != JsonValue::Type::Number || t->type != JsonValue::Type::Number) return false;
    if (!std::isfinite(p->number) || !std::isfinite(t->number)) return false;
    if (p->number <= 0.0 || p->number > 9007199254740991.0) return false;
    if (t->number <= 0.0 || t->number > 9007199254740991.0) return false;
    pidOut = static_cast<uint64_t>(p->number);
    tsOut = static_cast<int64_t>(t->number);
    const JsonValue* tg = v.find("target");
    targetOut = (tg && tg->isString()) ? tg->string : std::string();
    return true;
}

bool isServeAlive(const std::string& dir, const std::string& expectedTarget) {
    uint64_t pid = 0;
    int64_t ts = 0;
    std::string target;
    if (!readServeAlive(dir, pid, ts, target)) return false;
    if (!expectedTarget.empty() && !target.empty() && target != expectedTarget) return false;
    const int64_t now = static_cast<int64_t>(brolink::unix_time_ms());
    if (now - ts > kServeAliveMaxAgeMs || ts - now > kServeAliveMaxAgeMs) return false;
    return processAlive(pid);
}

// Kernel-managed advisory file lock on `<dir>/serve.lock` so concurrent `inbox take`
// calls serialize startup cleanly with zero TOCTOU or stale-lockfile races.
class SpawnMutex {
public:
    explicit SpawnMutex(const fs::path& path) {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
#if defined(_WIN32)
        const std::wstring wp = path.wstring();
        h_ = ::CreateFileW(wp.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h_ != INVALID_HANDLE_VALUE) {
            OVERLAPPED ov{};
            locked_ = ::LockFileEx(h_, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &ov) != 0;
        }
#else
        const std::string sp = pathString(path);
        fd_ = ::open(sp.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd_ >= 0) {
            for (;;) {
                if (::flock(fd_, LOCK_EX) == 0) {
                    locked_ = true;
                    break;
                }
                if (errno != EINTR || g_takeStop.load(std::memory_order_acquire)) break;
            }
        }
#endif
    }
    ~SpawnMutex() {
#if defined(_WIN32)
        if (h_ != INVALID_HANDLE_VALUE) {
            if (locked_) {
                OVERLAPPED ov{};
                ::UnlockFileEx(h_, 0, 1, 0, &ov);
            }
            ::CloseHandle(h_);
        }
#else
        if (fd_ >= 0) {
            if (locked_) ::flock(fd_, LOCK_UN);
            ::close(fd_);
        }
#endif
    }
    SpawnMutex(const SpawnMutex&) = delete;
    SpawnMutex& operator=(const SpawnMutex&) = delete;

private:
#if defined(_WIN32)
    HANDLE h_ = INVALID_HANDLE_VALUE;
#else
    int fd_ = -1;
#endif
    bool locked_ = false;
};

bool ensureServeRunning(const std::string& name, const std::string& about, bool replace, const std::string& dir,
                        const SpoolTarget& target, std::string& err) {
    const std::string tkey = spoolTargetKey(target);
    if (isServeAlive(dir, tkey)) return true;

#if !BRO_CTL_REMOTE
    if (!target.remote.empty()) {
        err = "--remote is only supported on Linux and Windows";
        return false;
    }
#endif

    // Serialize startup across concurrent `inbox take` processes with an OS file lock.
    SpawnMutex lock(u8path(dir) / "serve.lock");
    if (g_takeStop.load(std::memory_order_acquire)) {
        err = "interrupted while starting inbox serve daemon";
        return false;
    }
    // Re-check after acquiring lock in case another `take` just brought it up.
    if (isServeAlive(dir, tkey)) return true;

    const std::string exe = brolink::current_executable();
    if (exe.empty()) {
        err = "cannot locate bro-ctl executable to start inbox serve daemon";
        return false;
    }

    const fs::path errPath = u8path(dir) / "serve.err";
    std::error_code ec;
    fs::remove(errPath, ec);

    std::vector<std::string> argv = {exe};
    if (!target.remote.empty()) {
        argv.insert(argv.end(), {"--remote", target.remote});
        if (!target.remoteSocket.empty()) argv.insert(argv.end(), {"--remote-socket", target.remoteSocket});
        if (!target.sshCommand.empty()) argv.insert(argv.end(), {"--ssh-command", target.sshCommand});
        if (target.direct) argv.push_back("--direct");
        argv.insert(argv.end(), {"--idle", std::to_string(target.idleSeconds)});
    } else {
        if (const char* env = std::getenv("BRO_CTL_REMOTE"); env && *env) argv.push_back("--local");
        if (!target.socketName.empty()) argv.insert(argv.end(), {"-s", target.socketName});
        if (!target.socketPath.empty()) argv.insert(argv.end(), {"-S", target.socketPath});
    }
    argv.insert(argv.end(), {"inbox", "serve", name, "--spool", "--dir", dir});
    if (!about.empty()) argv.insert(argv.end(), {"--about", about});
    if (replace) argv.push_back("--replace");

    if (!brolink::spawn_detached(argv, &err)) {
        err = "cannot start inbox serve daemon: " + err;
        return false;
    }

    const auto timeout = std::chrono::seconds(target.remote.empty() ? 15 : 30);
    const auto until = Clock::now() + timeout;
    while (Clock::now() < until && !g_takeStop.load(std::memory_order_acquire)) {
        if (isServeAlive(dir, tkey)) return true;
        if (fs::exists(errPath, ec)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            std::string e;
            if (readFile(errPath, e)) {
                while (!e.empty() && (e.back() == '\n' || e.back() == '\r')) e.pop_back();
                err = e.empty() ? "inbox serve daemon failed" : e;
            } else {
                err = "inbox serve daemon failed";
            }
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    if (g_takeStop.load(std::memory_order_acquire)) {
        err = "interrupted while starting inbox serve daemon";
        return false;
    }
    err = "inbox serve daemon for '" + name + "' did not come up in time";
    return false;
}

bool parseWaitOption(const SpoolArgs& a, bool& infinite, double& waitSeconds) {
    if (!a.has("wait")) {
        infinite = true;
        waitSeconds = 0.0;
        return true;
    }
    const std::string raw = a.get("wait");
    if (raw.empty() || raw == "forever" || raw == "inf" || raw == "infinite" || raw == "-1") {
        infinite = true;
        waitSeconds = 0.0;
        return true;
    }
    char* end = nullptr;
    const double v = std::strtod(raw.c_str(), &end);
    if (end == raw.c_str() || (end && *end != '\0') || std::isnan(v)) return false;
    if (v < 0.0 || !std::isfinite(v) || v >= kMaxFiniteWaitSeconds) {
        infinite = true;
        waitSeconds = 0.0;
    } else {
        infinite = false;
        waitSeconds = v;
    }
    return true;
}

int runTake(const std::vector<std::string>& in, const std::string& runtimeDir, const SpoolTarget& target) {
    const SpoolArgs a = parseSpoolArgs(in, 2, {"wait", "dir", "about"});
    if (a.pos.empty() || !validInboxName(a.pos[0])) {
        std::fprintf(stderr, "usage: bro-ctl [--remote HOST] inbox take NAME [--about TEXT] "
                             "[--wait SECS|forever] [--dir DIR] [--no-replace] [--no-serve]\n");
        return 2;
    }
    bool infinite = true;
    double waitS = 0.0;
    if (!parseWaitOption(a, infinite, waitS)) {
        std::fprintf(stderr, "bro-ctl: invalid --wait value '%s' (expected seconds or 'forever')\n",
                     a.get("wait").c_str());
        return 2;
    }

    const std::string& name = a.pos[0];
    const std::string about = a.get("about");
    const bool replace = !a.has("no-replace");
    const bool autoServe = !a.has("no-serve");
    const std::string dir = a.get("dir", pathString(u8path(runtimeDir) / "inbox" / u8path(name)));
    const std::string tkey = spoolTargetKey(target);

    catchTakeStopSignals();

    if (autoServe) {
        std::string err;
        if (!ensureServeRunning(name, about, replace, dir, target, err)) {
            std::fprintf(stderr, "bro-ctl: %s\n", err.c_str());
            return 2;
        }
    }

    const auto deadline =
        infinite ? Clock::time_point::max()
                 : Clock::now() + std::chrono::milliseconds(static_cast<int64_t>(waitS * 1000.0));

    const fs::path pendingDir = u8path(dir) / "pending";
    const fs::path takenDir = u8path(dir) / "taken";
    std::error_code ec;
    fs::create_directories(takenDir, ec);
    auto lastHealthCheck = Clock::now();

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
        if (g_takeStop.load(std::memory_order_acquire)) return 130;
        if (!infinite && Clock::now() >= deadline) return 3;
        if (autoServe && Clock::now() - lastHealthCheck >= std::chrono::seconds(3)) {
            lastHealthCheck = Clock::now();
            if (!isServeAlive(dir, tkey)) {
                std::string err;
                if (!ensureServeRunning(name, about, replace, dir, target, err)) {
                    std::fprintf(stderr, "bro-ctl: %s\n", err.c_str());
                    return 2;
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

int runRespond(const std::vector<std::string>& in, const std::string& runtimeDir) {
    const SpoolArgs a = parseSpoolArgs(in, 2, {"file", "dir"});
    if (a.pos.size() < 2 || !validInboxName(a.pos[0])) {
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

std::string spoolTargetKey(const SpoolTarget& target) {
    if (!target.remote.empty()) return "remote:" + target.remote + ":" + target.remoteSocket;
    if (!target.socketPath.empty()) return "local-path:" + target.socketPath;
    if (!target.socketName.empty()) return "local-name:" + target.socketName;
    return "local:default";
}

bool validInboxName(const std::string& name) {
    if (name.empty() || name.size() > 64 || name == "." || name == "..") return false;
    for (unsigned char c : name) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
                        c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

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

void spoolTouchServeAlive(const std::string& dir, const std::string& about, const std::string& targetKey) {
    std::error_code ec;
    fs::remove(u8path(dir) / "serve.err", ec);
    JsonOut j;
    j.beginObject();
    j.key("pid").integer(static_cast<int64_t>(brolink::current_pid()));
    j.key("ts").integer(static_cast<int64_t>(brolink::unix_time_ms()));
    if (!targetKey.empty()) j.key("target").string(targetKey);
    if (!about.empty()) j.key("about").string(about);
    j.endObject();
    atomicWriteFile(u8path(dir) / "serve.alive", j.take() + "\n");
}

void spoolClearServeAlive(const std::string& dir) {
    uint64_t pid = 0;
    int64_t ts = 0;
    std::string target;
    if (readServeAlive(dir, pid, ts, target) && pid == brolink::current_pid()) {
        std::error_code ec;
        fs::remove(u8path(dir) / "serve.alive", ec);
    }
}

void spoolWriteServeError(const std::string& dir, const std::string& err) {
    atomicWriteFile(u8path(dir) / "serve.err", err + "\n");
}

void spoolRecordConnectError(const std::vector<std::string>& args, const std::string& runtimeDir,
                             const std::string& err) {
    if (args.size() < 3 || args[0] != "inbox" || args[1] != "serve") return;
    const SpoolArgs a = parseSpoolArgs(args, 2, {"about", "exec", "dir"});
    if (!a.has("spool") || a.pos.empty() || !validInboxName(a.pos[0])) return;
    const std::string dir = a.get("dir", pathString(u8path(runtimeDir) / "inbox" / u8path(a.pos[0])));
    spoolWriteServeError(dir, err);
}

bool isLocalInboxCommand(const std::vector<std::string>& args) {
    if (args.size() < 2 || args[0] != "inbox") return false;
    return args[1] == "take" || args[1] == "respond";
}

int runLocalInbox(const std::vector<std::string>& args, const std::string& runtimeDir, const SpoolTarget& target) {
    if (args[1] == "take") return runTake(args, runtimeDir, target);
    return runRespond(args, runtimeDir);
}

}  // namespace broctl
