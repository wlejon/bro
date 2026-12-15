// bro-ctl: drive and observe a running bro from a shell (docs/agent-control.md).
//
//   bro-ctl [-s NAME | -S PATH] [-o OUT] <command> [args...]
//   bro-ctl batch            commands from stdin, one per line, one connection
//   bro-ctl list             the control sockets of this user's bro processes
//
// A windowed or headless bro's socket is <app>-<pid>; -s takes that whole
// name, the app alone (when one process of it runs) or the pid.
//   bro-ctl profile <secs>   native CPU profile of the process (perf)
//
// Every other command is the engine's (bro-ctl help lists them). The request
// is the argv, the reply ok or not and a payload printed as it is
// (platform/control_protocol.h: brolink-framed messages over brolink's local
// IPC). Exit status: 0 ok, 1 the command failed, 2 no bro to talk to.
//
// Files: `-o -` sends a screenshot (or anything a command writes to a path)
// to stdout — `ssh host bro-ctl -o - screenshot > shot.png` — and `-o FILE`
// names where it goes. `record` also makes video.mp4 from its frames when
// ffmpeg is on the PATH.
//
// Remote (bro_ctl_remote.h): `bro-ctl --remote HOST <command>` runs the
// command in a remote session's engine through broremote's text lane, held
// open between commands by a local agent; an output file comes back in the
// reply (the request's outArg) rather than being written on the host.

#include "ctl/bro_ctl_inbox.h"
#include "platform/control_protocol.h"
#include "util/json_in.h"
#if BRO_CTL_REMOTE
#include "ctl/bro_ctl_remote.h"
#endif

#include <brolink/paths.h>
#include <brolink/stream.h>
#include <brolink/wire.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

namespace {

namespace control = bro::platform::control;

long processId() { return static_cast<long>(brolink::current_pid()); }

// The files a command writes for bro-ctl to pass on (-o -) and perf's data
// go in the control channel's private directory, which the engine uses too.
std::string runtimeDir() {
    std::string dir = brolink::runtime_dir(control::kApp);
    if (dir.empty()) {
        std::error_code ec;
        dir = std::filesystem::temp_directory_path(ec).string();
    }
    return dir;
}

std::string addressOf(const std::string& name) { return brolink::local_address(control::kApp, name); }

// Where the endpoints are, for messages: the socket directory, or on
// Windows the pipe namespace.
std::string endpointsWhere() {
#if defined(_WIN32)
    return "the named pipes \\\\.\\pipe\\" + std::string(control::kApp) + "-<SID>-*";
#else
    return runtimeDir();
#endif
}

std::string quote(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    std::snprintf(b, sizeof(b), "\\u%04x", c);
                    out += b;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out + "\"";
}

// Whether a server answers at `address` (and passes brolink's peer check).
bool answers(const std::string& address) { return brolink::connect_local(address) != nullptr; }

// The endpoint names that answer.
std::vector<std::string> liveNames() {
    std::vector<std::string> live;
    for (const auto& n : brolink::list_local(control::kApp))
        if (answers(addressOf(n))) live.push_back(n);
    return live;
}

bool allDigits(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s)
        if (c < '0' || c > '9') return false;
    return true;
}

// Does a socket's stem answer to `-s NAME`? The whole name (`term-4242`),
// the app (`term`, matching `term-<pid>`), or the pid (`4242`).
bool nameMatches(const std::string& stem, const std::string& name) {
    if (stem == name) return true;
    const size_t dash = stem.rfind('-');
    if (dash == std::string::npos) return false;
    const std::string app = stem.substr(0, dash), pid = stem.substr(dash + 1);
    if (!allDigits(pid)) return false;
    return app == name || pid == name;
}

std::string pickOne(const std::vector<std::string>& live, const std::string& what, std::string& why) {
    if (live.size() == 1) return addressOf(live[0]);
    if (live.empty()) why = "no running bro serves a control socket " + what + " in " + endpointsWhere() +
                            " (bro --drm serves one; elsewhere start it with BRO_CONTROL=1)";
    else {
        why = "several bro processes answer" + (what.empty() ? std::string() : " " + what) +
              "; pick one with -s NAME (app-pid, app or pid):";
        for (const auto& n : live) why += "\n  " + n;
    }
    return {};
}

// The address to use: -S, -s, $BRO_CONTROL_SOCKET, display, else the one live endpoint.
std::string resolveSocket(const std::string& path, const std::string& name, std::string& why) {
    if (!path.empty()) return path;
    const std::vector<std::string> names = brolink::list_local(control::kApp);
    auto have = [&](const std::string& n) { return std::find(names.begin(), names.end(), n) != names.end(); };
    if (!name.empty()) {
        // An exact name first (display, or what BRO_CONTROL=<name> chose),
        // even if it does not answer: connecting says why.
        if (have(name)) return addressOf(name);
        std::vector<std::string> match;
        for (const auto& n : liveNames())
            if (nameMatches(n, name)) match.push_back(n);
        return pickOne(match, "to -s " + name, why);
    }
    if (const char* env = std::getenv("BRO_CONTROL_SOCKET"); env && *env) return env;
    if (have("display")) return addressOf("display");
    return pickOne(liveNames(), "", why);
}

// One connection: requests out, replies back by id (control_protocol.h). To
// a local engine, to the agent of a remote session (which speaks the same
// protocol), or with --remote --direct over a text-only session of its own.
struct Conn final : broctl::Caller {
    std::unique_ptr<brolink::Stream> stream;
    brolink::wire::MessageSplitter split{control::kMaxMessage};
    uint64_t nextId = 1;
    uint64_t sent = 0;
    // The engine is on another machine: an output file comes back in the
    // reply (outArg) instead of being written where the engine runs.
    bool remote_ = false;
#if BRO_CTL_REMOTE
    std::unique_ptr<broctl::DirectLink> direct;
#endif

    // One command and its reply: ok, payload and the outArg file's bytes.
    // False when the connection died or spoke something else.
    bool remote() const override { return remote_; }
    bool call(const std::vector<std::string>& argv, size_t outArg, bool& ok, std::string& payload,
              std::string& file) override {
#if BRO_CTL_REMOTE
        if (direct) return direct->call(argv, outArg, ok, payload, file);
#endif
        sent = nextId++;
        if (!stream->write(control::encodeRequest(sent, argv, outArg))) return false;
        brolink::wire::MessageSplitter::Message m;
        for (;;) {
            while (split.next(m)) {
                uint64_t id = 0;
                if (m.type != control::kReply || !control::decodeReply(m.payload, id, ok, payload, file)) return false;
                if (id == sent) return true;
            }
            if (split.error()) return false;
            char tmp[65536];
            const size_t r = stream->read(tmp, sizeof(tmp));
            if (r == 0) return false;
            split.feed(tmp, r);
        }
    }
    bool call(const std::vector<std::string>& argv, bool& ok, std::string& payload) {
        std::string file;
        return call(argv, 0, ok, payload, file);
    }
};

std::string jsonString(const std::string& json, const std::string& key) {
    bro::util::JsonValue root;
    if (!bro::util::parseJson(json, root) || !root.isObject()) return {};
    if (const bro::util::JsonValue* v = root.find(key); v && v->isString()) return v->string;
    return {};
}

// One argument for std::system's shell: cmd.exe on Windows, sh elsewhere.
std::string shellArg(const std::string& s) {
#if defined(_WIN32)
    // Inside cmd.exe double-quotes, `"` closes the quote (so `""` would let
    // following `&`/`|`/`^` be parsed as shell metacharacters). Reject quotes
    // and newlines by escaping them outside quotes with `^` / stripping `\r\n`.
    std::string out = "\"";
    for (char c : s) {
        if (c == '\r' || c == '\n' || c == '\0') continue;
        if (c == '"') out += "\"^\"\"";
        else if (c == '%') out += "%%";
        else out += c;
    }
    return out + "\"";
#else
    std::string out = "'";
    for (char c : s) out += (c == '\'') ? std::string("'\\''") : std::string(1, c);
    return out + "'";
#endif
}

// ffmpeg turns a recording's frames.ffconcat into video.mp4. The concat
// demuxer reads the frames relative to the .ffconcat file, so no cd is
// needed and the command is the same on every shell but for the quoting.
std::string ffmpegCommand(const std::string& dir) {
    const std::filesystem::path d(dir);
    const std::filesystem::path wav = d / "audio.wav";
    const bool hasAudio = std::filesystem::exists(wav);
    std::string cmd = "ffmpeg -loglevel error -y -f concat -safe 0 -i " + shellArg((d / "frames.ffconcat").string());
    if (hasAudio) cmd += " -i " + shellArg(wav.string());
    cmd += " -fps_mode cfr -r 60 -pix_fmt yuv420p -c:v libx264 -preset veryfast";
    if (hasAudio) cmd += " -c:a aac -b:a 192k -shortest";
    cmd += " " + shellArg((d / "video.mp4").string());
#if defined(_WIN32)
    // cmd /c strips the outer quotes of a line that starts with one; wrapping
    // the whole line keeps the inner ones.
    cmd = "\"" + cmd + "\"";
#endif
    return cmd;
}

bool onPath(const char* tool) {
#if defined(_WIN32)
    std::string cmd = std::string("where ") + tool + " >NUL 2>&1";
#else
    std::string cmd = std::string("command -v ") + tool + " >/dev/null 2>&1";
#endif
    return std::system(cmd.c_str()) == 0;
}

int printReply(bool ok, const std::string& payload) {
    if (ok) {
        std::fwrite(payload.data(), 1, payload.size(), stdout);
        if (!payload.empty() && payload.back() != '\n') std::fputc('\n', stdout);
        return 0;
    }
    std::fprintf(stderr, "bro-ctl: %s\n", payload.c_str());
    return 1;
}

bool catFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::cout << in.rdbuf();
    std::cout.flush();
    return true;
}

// Shell-like split of one batch line: whitespace, '...' and "..." quoting, \ escapes,
// and a line starting with '#' is a comment.
std::vector<std::string> splitLine(const std::string& line) {
    std::vector<std::string> out;
    std::string cur;
    bool have = false;
    char q = 0;
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (q) {
            if (c == q) q = 0;
            else if (c == '\\' && q == '"' && i + 1 < line.size()) cur += line[++i];
            else cur += c;
        } else if (c == '\'' || c == '"') {
            q = c;
            have = true;
        } else if (c == '\\' && i + 1 < line.size()) {
            cur += line[++i];
            have = true;
        } else if (c == ' ' || c == '\t') {
            if (have) out.push_back(cur);
            cur.clear();
            have = false;
        } else if (c == '#' && out.empty() && !have) {
            break;  // a comment line; elsewhere '#' starts a selector (#id)
        } else {
            cur += c;
            have = true;
        }
    }
    if (have) out.push_back(cur);
    return out;
}

void usage() {
    std::fprintf(stderr,
                 "usage: bro-ctl [-s NAME | -S PATH] [-o OUT|-] <command> [args...]\n"
                 "       bro-ctl eval-file <path> [--timeout=10000]\n"
                 "       bro-ctl batch < commands      (one command per line)\n"
                 "       bro-ctl list | profile <seconds> [--top=40]\n"
                 "       bro-ctl help                  (the running engine's commands)\n"
                 "       bro-ctl --remote HOST [--remote-socket NAME] [--direct] [-o OUT|-] <command> [args...]\n"
                 "           a remote session's engine over broremote's text lane ($BRO_CTL_REMOTE sets HOST;\n"
                 "           --local ignores it). A local agent holds the session between commands\n"
                 "           (--idle SECS, default 1800); --direct uses one ssh per command.\n"
                 "       bro-ctl --remote HOST connect | disconnect   (start / stop that agent)\n"
                 "       bro-ctl agents | ask NAME TEXT... [--file PATH]... [--wait SECS] [--async]\n"
                 "       bro-ctl inbox serve NAME [--about TEXT] [--exec CMD] | result ID | status ID [--follow] | log\n"
                 "           the session's agent inbox (docs/agent-inbox.md)\n");
}

// A command's file output: screenshot takes its path as the first argument,
// record its directory as the second. `-o -` writes to a temp file and then
// to stdout.
struct OutputPlan {
    std::string path;
    bool toStdout = false;
};

int runOne(Conn& c, std::vector<std::string> argv, const std::string& out) {
    OutputPlan plan;
    const std::string cmd = argv[0];
    plan.toStdout = (out == "-");
    size_t outArg = 0;  // remote: where the output path went (its file comes back in the reply)
    if (!out.empty() && c.remote_ && cmd == "record") {
        std::fprintf(stderr, "bro-ctl: record -o does not cross --remote (the frames stay on the host; "
                             "record there and copy the directory)\n");
        return 1;
    }
    if (!out.empty() && (cmd == "screenshot" || cmd == "record" || cmd == "shot")) {
        // Remote, the engine writes a file of its own and returns it: the
        // argument only carries the extension (and names the file in the reply).
        if (c.remote_) plan.path = plan.toStdout ? std::string("stdout.png") : out;
        else plan.path = plan.toStdout ? (std::filesystem::path(runtimeDir()) /
                                          ("stdout-" + std::to_string(processId()) + (cmd == "record" ? "" : ".png")))
                                             .string()
                                       : out;
        // Insert the path where the command reads it.
        std::vector<std::string> pos;
        size_t firstPos = 0, nPos = 0;
        for (size_t i = 1; i < argv.size(); ++i)
            if (argv[i].rfind("--", 0) != 0) {
                if (!nPos) firstPos = i;
                ++nPos;
            }
        auto isHandle = [](const std::string& s) {
            const size_t dot = s.find('.');
            const bool el = dot != std::string::npos && dot > 0 && dot + 1 < s.size() &&
                            s.find_first_not_of("0123456789.") == std::string::npos;
            const bool win = s.size() > 1 && s[0] == 'w' && s.find_first_not_of("0123456789", 1) == std::string::npos;
            return el || win;
        };
        if (cmd == "shot" && nPos && isHandle(argv[firstPos])) {  // shot <handle> [path]
            size_t second = 0;
            for (size_t i = firstPos + 1; i < argv.size() && !second; ++i)
                if (argv[i].rfind("--", 0) != 0) second = i;
            if (second) outArg = second;
            else argv.insert(argv.begin() + (outArg = firstPos + 1), plan.path);
        } else if (cmd == "screenshot" || cmd == "shot") {
            if (nPos) outArg = firstPos;
            else outArg = argv.size(), argv.push_back(plan.path);
        } else {  // record [seconds] [dir]
            if (nPos == 0) argv.insert(argv.begin() + 1, {"3", plan.path}), outArg = 2;
            else if (nPos == 1) argv.insert(argv.begin() + (outArg = firstPos + 1), plan.path);
            else outArg = firstPos + 1;
        }
        argv[outArg] = plan.path;
        if (!c.remote_) outArg = 0;
    }
    if (cmd == "eval-file") {
        std::string filePath;
        std::vector<std::string> options;
        for (size_t i = 1; i < argv.size(); ++i) {
            if (argv[i] == "--timeout" && i + 1 < argv.size()) {
                options.push_back("--timeout=" + argv[++i]);
            } else if (argv[i].rfind("--", 0) == 0) {
                options.push_back(argv[i]);
            } else if (filePath.empty()) {
                filePath = argv[i];
            } else {
                std::fprintf(stderr, "bro-ctl: eval-file: unexpected argument '%s'\n", argv[i].c_str());
                return 1;
            }
        }
        if (filePath.empty()) {
            std::fprintf(stderr, "bro-ctl: usage: eval-file <path> [--timeout=10000]\n");
            return 1;
        }
        const std::filesystem::path fsPath(std::u8string(filePath.begin(), filePath.end()));
        std::error_code ec;
        if (std::filesystem::is_directory(fsPath, ec)) {
            std::fprintf(stderr, "bro-ctl: eval-file: '%s' is a directory\n", filePath.c_str());
            return 1;
        }
        std::ifstream in(fsPath, std::ios::binary);
        if (!in) {
            std::fprintf(stderr, "bro-ctl: eval-file: cannot read '%s': %s\n", filePath.c_str(), std::strerror(errno));
            return 1;
        }
        std::stringstream ss;
        ss << in.rdbuf();
        if (in.bad()) {
            std::fprintf(stderr, "bro-ctl: eval-file: failed reading '%s'\n", filePath.c_str());
            return 1;
        }
        argv.clear();
        argv.push_back("eval");
        argv.push_back(ss.str());
        for (auto& opt : options) argv.push_back(std::move(opt));
    } else if (cmd == "eval") {
        // eval -  : the script from stdin;  eval -f FILE : from a file.
        for (size_t i = 1; i < argv.size(); ++i) {
            if (argv[i] == "-") {
                std::stringstream ss;
                ss << std::cin.rdbuf();
                argv[i] = ss.str();
            } else if (argv[i] == "-f" && i + 1 < argv.size()) {
                std::ifstream in(argv[i + 1], std::ios::binary);
                if (!in.is_open()) {
                    std::fprintf(stderr, "bro-ctl: eval -f: cannot open '%s'\n", argv[i + 1].c_str());
                    return 2;
                }
                std::stringstream ss;
                ss << in.rdbuf();
                argv[i] = ss.str();
                argv.erase(argv.begin() + i + 1);
            }
        }
    }
    bool ok = false;
    std::string payload, file;
    if (!c.call(argv, outArg, ok, payload, file)) {
        if (plan.toStdout && !c.remote_ && !plan.path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(plan.path, ec);
        }
        std::fprintf(stderr, "bro-ctl: the connection closed before a reply%s%s\n", payload.empty() ? "" : ": ",
                     payload.c_str());
        return 2;
    }
    if (outArg) {
        // Remote: the file came back in the reply; it goes where -o said.
        if (ok && file.empty()) {
            std::fprintf(stderr, "bro-ctl: the reply carried no file (%s)\n", payload.c_str());
            return 1;
        }
        if (ok && plan.toStdout) {
            std::fwrite(file.data(), 1, file.size(), stdout);
            std::fflush(stdout);
        } else if (ok) {
            std::ofstream o(std::filesystem::path(std::u8string(plan.path.begin(), plan.path.end())), std::ios::binary);
            o.write(file.data(), static_cast<std::streamsize>(file.size()));
            if (!o) {
                std::fprintf(stderr, "bro-ctl: cannot write %s\n", plan.path.c_str());
                return 1;
            }
        }
        if (plan.toStdout) {
            std::fwrite(payload.data(), 1, payload.size(), stderr);
            if (!payload.empty() && payload.back() != '\n') std::fputc('\n', stderr);
            return ok ? 0 : 1;
        }
        return printReply(ok, payload);
    }
    if (ok && cmd == "record" && !argv.empty()) {
        const std::string dir = jsonString(payload, "dir");
        bool wantVideo = true;
        for (const auto& a : argv)
            if (a == "--no-video") wantVideo = false;
        if (!dir.empty() && wantVideo && onPath("ffmpeg")) {
            const std::string video = (std::filesystem::path(dir) / "video.mp4").string();
            if (std::system(ffmpegCommand(dir).c_str()) == 0 && !plan.toStdout && !payload.empty() &&
                payload.back() == '}') {
                payload.insert(payload.size() - 1, ",\"video\":" + quote(video));
            }
        }
        if (plan.toStdout) {
            const bool sent = catFile(dir + "/video.mp4") || catFile(dir + "/contact.png");
            std::error_code ec;
            if (!dir.empty()) std::filesystem::remove_all(dir, ec);
            if (!plan.path.empty() && plan.path != dir) std::filesystem::remove_all(plan.path, ec);
            return sent ? 0 : 1;
        }
    }
    if (ok && plan.toStdout && !plan.path.empty()) {
        const bool sent = catFile(plan.path);
        std::error_code ec;
        std::filesystem::remove_all(plan.path, ec);
        return sent ? 0 : 1;
    }
    // With -o - stdout carries only the file's bytes: text goes to stderr.
    if (plan.toStdout) {
        if (!c.remote_ && !plan.path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(plan.path, ec);
        }
        std::fwrite(payload.data(), 1, payload.size(), stderr);
        if (!payload.empty() && payload.back() != '\n') std::fputc('\n', stderr);
        if (!ok) return 1;
        return 0;
    }
    return printReply(ok, payload);
}

int runProfile(Conn& c, const std::vector<std::string>& argv) {
    double secs = argv.size() > 1 ? std::atof(argv[1].c_str()) : 3.0;
    if (secs <= 0) secs = 3.0;
    int top = 40;
    for (const auto& a : argv)
        if (a.rfind("--top=", 0) == 0) top = std::atoi(a.c_str() + 6);
    if (c.remote_) {
        std::fprintf(stderr, "bro-ctl: profile runs perf on the host: ssh there and run it\n");
        return 1;
    }
    bool ok = false;
    std::string info;
    if (!c.call({"info"}, ok, info) || !ok) {
        std::fprintf(stderr, "bro-ctl: info failed\n");
        return 2;
    }
    const size_t p = info.find("\"pid\":");
    if (p == std::string::npos) return std::fprintf(stderr, "bro-ctl: no pid in info\n"), 1;
    const long pid = std::strtol(info.c_str() + p + 6, nullptr, 10);
    if (!onPath("perf")) {
        std::fprintf(stderr, "bro-ctl: profile needs perf (pacman -S perf / apt install linux-perf)\n");
        return 1;
    }
    const std::string data = runtimeDir() + "/perf-" + std::to_string(processId()) + ".data";
    if (data.find('\'') != std::string::npos || data.find('\n') != std::string::npos) {
        std::fprintf(stderr, "bro-ctl: unsupported characters in runtimeDir path\n");
        return 1;
    }
    const std::string cmd =
        "perf record -q -F 1999 -p " + std::to_string(pid) + " -o '" + data + "' -- sleep " +
        std::to_string(secs) + " >/dev/null 2>&1 && perf report -i '" + data +
        "' --stdio --no-children --sort dso,symbol --percent-limit 0.3 "
        "2>/dev/null | grep -v '^#' | grep -v '^$' | sed 's/ *$//' | head -n " +
        std::to_string(top) +
        "; echo; echo '--- by thread (tid:name) ---'; "
        "perf report -i '" +
        data + "' --stdio --no-children --sort pid 2>/dev/null | grep -v '^#' | "
        "grep -v '^$' | sed 's/ *$//' | head -n 20; rm -f '" +
        data + "'";
    return std::system(cmd.c_str()) == 0 ? 0 : 1;
}

// A fresh connection to the same engine c talks to (the inbox's serve keeps
// one to poll and one to answer). Set in main().
broctl::CallerFactory g_open;

// profile, batch, the inbox's own, or one command, on an open connection.
int runCommands(Conn& c, const std::vector<std::string>& args, const std::string& out) {
    if (args[0] == "profile") return runProfile(c, args);
    if (broctl::isInboxCommand(args)) return broctl::runInbox(args, c, g_open, runtimeDir());
    if (args[0] == "batch") {
        int status = 0;
        std::string line;
        while (std::getline(std::cin, line)) {
            auto argvLine = splitLine(line);
            if (argvLine.empty()) continue;
            std::printf("$ %s\n", line.c_str());
            std::fflush(stdout);
            if (argvLine[0] == "sleep" && argvLine.size() > 1) {
                std::this_thread::sleep_for(std::chrono::duration<double>(std::atof(argvLine[1].c_str())));
                continue;
            }
            int rc = runOne(c, argvLine, {});
            std::fflush(stdout);
            if (rc == 2) return 2;
            if (rc) status = 1;
        }
        return status;
    }
    return runOne(c, args, out);
}

}  // namespace

int main(int argc, char** argv) {
    std::string name, path, out;
    std::string remote, remoteSocket, sshCommand;
    bool direct = false, agent = false;
    int idle = 1800;
    if (const char* env = std::getenv("BRO_CTL_REMOTE"); env && *env) remote = env;
    int i = 1;
    for (; i < argc; ++i) {
        std::string a = argv[i];
        if ((a == "-s" || a == "--name") && i + 1 < argc) name = argv[++i];
        else if ((a == "-S" || a == "--socket") && i + 1 < argc) path = argv[++i];
        else if ((a == "-o" || a == "--out") && i + 1 < argc) out = argv[++i];
        else if ((a == "-r" || a == "--remote") && i + 1 < argc) remote = argv[++i];
        else if (a == "--local") remote.clear();
        else if (a == "--remote-socket" && i + 1 < argc) remoteSocket = argv[++i];
        else if (a == "--ssh-command" && i + 1 < argc) sshCommand = argv[++i];
        else if (a == "--direct") direct = true;
        else if (a == "--agent") agent = true;
        else if (a == "--idle" && i + 1 < argc) idle = std::max(10, std::atoi(argv[++i]));
        else if (a == "-h" || a == "--help") return usage(), 0;
        else break;
    }
    if ((i >= argc && !agent) || (agent && remote.empty())) return usage(), 2;
    std::vector<std::string> args(argv + i, argv + argc);

#if defined(_WIN32)
    // Replies (a PNG to stdout with -o -) are bytes, not text.
    ::_setmode(::_fileno(stdout), _O_BINARY);
#endif

    if (!remote.empty()) {
#if BRO_CTL_REMOTE
        broctl::RemoteTarget t;
        t.host = remote;
        if (!remoteSocket.empty()) t.socket = remoteSocket, t.socketGiven = true;
        t.sshCommand = sshCommand;
        t.idleSeconds = idle;
        if (agent) return broctl::runAgent(t);
        Conn c;
        c.remote_ = true;
        std::string err;
        if (args[0] == "disconnect") {
            // The agent, if one is up; nothing to do otherwise.
            const std::string address = brolink::local_address("bro-ctl-remote", broctl::agentEndpoint(t));
            c.stream = brolink::connect_local(address);
            if (!c.stream) return std::printf("no agent for %s\n", remote.c_str()), 0;
            bool ok = false;
            std::string payload;
            if (!c.call({"@agent", "stop"}, ok, payload)) return 0;
            return printReply(ok, payload);
        }
        g_open = [t, direct](std::string& e) -> std::unique_ptr<broctl::Caller> {
            auto n = std::make_unique<Conn>();
            n->remote_ = true;
            if (direct) n->direct = broctl::DirectLink::open(t, e);
            else n->stream = broctl::connectAgent(t, e);
            if (!n->direct && !n->stream) return nullptr;
            return n;
        };
        if (direct) {
            c.direct = broctl::DirectLink::open(t, err);
            if (!c.direct) return std::fprintf(stderr, "bro-ctl: %s\n", err.c_str()), 2;
        } else {
            c.stream = broctl::connectAgent(t, err);
            if (!c.stream) return std::fprintf(stderr, "bro-ctl: %s\n", err.c_str()), 2;
        }
        if (args[0] == "connect") {
            if (direct) return std::printf("connected to %s (direct)\n", remote.c_str()), 0;
            bool ok = false;
            std::string payload;
            if (!c.call({"@agent", "status"}, ok, payload)) return 2;
            return printReply(ok, payload);
        }
        return runCommands(c, args, out);
#else
        std::fprintf(stderr, "bro-ctl: --remote is only supported on Linux and Windows\n");
        return 2;
#endif
    }

    if (args[0] == "list") {
        for (const auto& n : brolink::list_local(control::kApp)) {
            const std::string address = addressOf(n);
            std::printf("%s%s\n", address.c_str(), answers(address) ? "" : "  (stale)");
        }
        return 0;
    }

    std::string why;
    const std::string sock = resolveSocket(path, name, why);
    if (sock.empty()) return std::fprintf(stderr, "bro-ctl: %s\n", why.c_str()), 2;
    Conn c;
    std::string err;
    c.stream = brolink::connect_local(sock, &err);
    if (!c.stream) return std::fprintf(stderr, "bro-ctl: %s\n", err.c_str()), 2;
    g_open = [sock](std::string& e) -> std::unique_ptr<broctl::Caller> {
        auto n = std::make_unique<Conn>();
        n->stream = brolink::connect_local(sock, &e);
        if (!n->stream) return nullptr;
        return n;
    };

    return runCommands(c, args, out);
}
