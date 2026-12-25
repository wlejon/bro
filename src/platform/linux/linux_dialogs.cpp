// Native dialogs on Linux. Files come from xdg-desktop-portal's FileChooser:
// the desktop's own dialog, in a process of its own. The portal has no plain
// message box, so those are zenity's or kdialog's, whichever is installed.
//
// Neither is a child of the window (that needs xdg-foreign), and both leave
// this process free: the blocking calls wait here, keep the compositor's
// pings answered and watch for a cancel.
#include "platform/linux/linux_services.h"
#include "platform/linux/uri_list.h"
#include "platform/window_system.h"
#include "util/interrupt.h"
#include "util/log.h"
#include "util/process_spawn.h"

#if defined(BRO_HAVE_BRODBUS) && BRO_HAVE_BRODBUS
#include "brodbus/bus.h"
#endif

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <thread>

extern char** environ;

namespace bro::platform {

namespace {

constexpr auto kWaitStep = std::chrono::milliseconds(8);

// The blocking waits end on these as on a Cancel: Ctrl+C or SIGTERM, and
// Dialogs::cancelBlocking (`bro-ctl pick --cancel`).
bool givenUp() { return util::interrupted() || Dialogs::blockingCancelRequested(); }

#if defined(BRO_HAVE_BRODBUS) && BRO_HAVE_BRODBUS

constexpr const char* kPortal = "org.freedesktop.portal.Desktop";
constexpr const char* kPortalPath = "/org/freedesktop/portal/desktop";
constexpr const char* kRequest = "org.freedesktop.portal.Request";

// `png` as the glob `*.[pP][nN][gG]`: the portal's globs mind case.
std::string globFor(const std::string& extension) {
    if (extension == "*") return "*";
    std::string glob = "*.";
    for (const char c : extension) {
        const auto u = static_cast<unsigned char>(c);
        if (std::isalpha(u)) {
            glob += '[';
            glob += static_cast<char>(std::tolower(u));
            glob += static_cast<char>(std::toupper(u));
            glob += ']';
        } else {
            glob += c;
        }
    }
    return glob;
}

// One a{sv} entry whose value is a `type`, written by `value`.
template <class F>
void option(brodbus::Message& m, const char* key, const char* type, F&& value) {
    m.open_container('e', "sv");
    m.append_string(key);
    m.open_container('v', type);
    value();
    m.close_container();
    m.close_container();
}

void appendPath(brodbus::Message& m, const char* key, const std::string& path) {
    std::vector<uint8_t> bytes(path.begin(), path.end());
    bytes.push_back(0);  // the portal's paths are NUL-terminated bytes
    option(m, key, "ay", [&] { m.append_byte_list(bytes); });
}

void appendOptions(brodbus::Message& m, const DialogBackend::FileDialogRequest& r, const std::string& token) {
    using Kind = DialogBackend::FileDialogKind;
    m.open_container('a', "{sv}");
    option(m, "handle_token", "s", [&] { m.append_string(token); });
    if (r.kind != Kind::SaveFile && r.allowMultiple) option(m, "multiple", "b", [&] { m.append_bool(true); });
    if (r.kind == Kind::OpenFolder) option(m, "directory", "b", [&] { m.append_bool(true); });
    if (!r.defaultLocation.empty()) {
        const std::filesystem::path p(r.defaultLocation);
        if (r.kind == Kind::SaveFile) {
            if (p.has_filename()) option(m, "current_name", "s", [&] { m.append_string(p.filename().string()); });
            if (p.is_absolute()) appendPath(m, "current_folder", p.parent_path().string());
        } else {
            std::error_code ec;
            appendPath(m, "current_folder", std::filesystem::absolute(p, ec).string());
        }
    }
    if (!r.filters.empty() && r.kind != Kind::OpenFolder) {
        option(m, "filters", "a(sa(us))", [&] {
            m.open_container('a', "(sa(us))");
            for (const auto& f : r.filters) {
                m.open_container('r', "sa(us)");
                m.append_string(f.name);
                m.open_container('a', "(us)");
                for (size_t at = 0; at <= f.pattern.size();) {
                    size_t end = f.pattern.find(';', at);
                    if (end == std::string::npos) end = f.pattern.size();
                    m.open_container('r', "us");
                    m.append_uint32(0);  // a glob
                    m.append_string(globFor(f.pattern.substr(at, end - at)));
                    m.close_container();
                    at = end + 1;
                }
                m.close_container();
                m.close_container();
            }
            m.close_container();
        });
    }
    m.close_container();
}

class PortalDialog final : public DialogBackend::PendingFileDialog {
public:
    explicit PortalDialog(const DialogBackend::FileDialogRequest& request) {
        std::string err;
        bus_ = brodbus::Bus::open_user(&err);
        if (!bus_) {
            fail("no session bus (" + err + ")");
            return;
        }

        // The answer is a signal on an object named after us and our token.
        // Listening before asking is what keeps a fast answer from being
        // missed.
        static std::atomic<uint32_t> serial{0};
        const std::string token = "bro_" + std::to_string(::getpid()) + "_" + std::to_string(++serial);
        std::string sender = bus_->unique_name();
        if (!sender.empty() && sender[0] == ':') sender.erase(0, 1);
        for (char& c : sender)
            if (c == '.') c = '_';
        handle_ = std::string(kPortalPath) + "/request/" + sender + "/" + token;
        listen();

        using Kind = DialogBackend::FileDialogKind;
        const bool save = request.kind == Kind::SaveFile;
        const char* title = save ? "Save File" : request.kind == Kind::OpenFolder ? "Select Folder" : "Open File";
        std::string handle;
        const bool asked = bus_->call_method(
            kPortal, kPortalPath, "org.freedesktop.portal.FileChooser", save ? "SaveFile" : "OpenFile",
            [&](brodbus::Message& m) {
                m.append_string("");  // no parent window
                m.append_string(title);
                appendOptions(m, request, token);
            },
            [&](brodbus::Message& reply) { reply.read_object_path(&handle); }, &err,
            /*timeout_usec=*/10'000'000);
        if (!asked) {
            fail("xdg-desktop-portal has no file dialog to show (" + err + ")");
            return;
        }
        if (!handle.empty() && handle != handle_) {  // a portal before 0.9
            handle_ = handle;
            listen();
        }
    }

    ~PortalDialog() override { close(); }

    bool poll(bool& ok, std::vector<std::string>& picked, std::string& refusal) override {
        while (!answered_) {
            const int r = bus_->process();
            if (r > 0) continue;
            if (r < 0) fail("lost the session bus");
            break;
        }
        if (!answered_) return false;
        ok = refusal_.empty();
        picked = picked_;
        refusal = refusal_;
        return true;
    }

    /// Take the dialog down, unanswered.
    void close() {
        if (answered_ || !bus_) return;
        answered_ = true;
        bus_->call_method(kPortal, handle_, kRequest, "Close", nullptr, nullptr, nullptr, 1'000'000);
    }

private:
    void fail(const std::string& why) {
        LOG_WARN("dialog: refused: %s", why.c_str());
        refusal_ = "file dialog refused: " + why;
        answered_ = true;
    }

    void listen() {
        slot_ = bus_->add_match(std::string("type='signal',sender='") + kPortal + "',interface='" + kRequest +
                                    "',member='Response',path='" + handle_ + "'",
                                brodbus::Bus::SignalCallback([this](brodbus::Message& m) { response(m); }));
    }

    // (u response, a{sv} results): 0 answered, 1 cancelled, 2 ended otherwise.
    void response(brodbus::Message& m) {
        uint32_t code = 2;
        m.read_uint32(&code);
        if (code == 0 && m.enter_container('a', "{sv}") > 0) {
            while (m.enter_container('e', "sv") > 0) {
                std::string key;
                m.read_string(&key);
                if (key == "uris" && m.enter_container('v', "as") > 0) {
                    std::vector<std::string> uris;
                    m.read_string_list(&uris);
                    for (const std::string& uri : uris)
                        for (std::string& path : pathsFromUriList(uri)) picked_.push_back(std::move(path));
                    m.exit_container();
                } else {
                    m.skip("v");
                }
                m.exit_container();
            }
            m.exit_container();
        }
        answered_ = true;
    }

    std::unique_ptr<brodbus::Bus> bus_;
    brodbus::Slot slot_;  // goes before the bus
    std::string handle_;
    bool answered_ = false;
    std::vector<std::string> picked_;
    std::string refusal_;
};

#else

class PortalDialog final : public DialogBackend::PendingFileDialog {
public:
    explicit PortalDialog(const DialogBackend::FileDialogRequest&) {}
    bool poll(bool& ok, std::vector<std::string>&, std::string& refusal) override {
        ok = false;
        refusal = "file dialog refused: this build has no D-Bus, which xdg-desktop-portal is reached over";
        return true;
    }
    void close() {}
};

#endif

// `text` as the rich text kdialog shows plain: it would read markup in it.
std::string kdialogText(const std::string& text) {
    std::string out = "<qt>";
    for (const char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '\n') out += "<br>";
        else out += c;
    }
    return out + "</qt>";
}

std::vector<std::string> messageBoxCommand(const std::string& message, const DialogBackend::Buttons& buttons) {
    const bool question = !buttons.no.empty();
    if (const std::string zenity = util::findOnPath("zenity"); !zenity.empty()) {
        std::vector<std::string> argv = {zenity, question ? "--question" : "--info", "--no-markup",
                                         "--title=", "--text=" + message, "--ok-label=" + buttons.yes};
        if (question) argv.push_back("--cancel-label=" + buttons.no);
        return argv;
    }
    if (const std::string kdialog = util::findOnPath("kdialog"); !kdialog.empty()) {
        if (question)
            return {kdialog, "--yes-label", buttons.yes, "--no-label", buttons.no, "--yesno", kdialogText(message)};
        return {kdialog, "--msgbox", kdialogText(message)};
    }
    return {};
}

class LinuxDialogs final : public DialogBackend {
public:
    std::optional<bool> messageBox(Window*, const std::string& message, const Buttons& buttons) override {
        const std::vector<std::string> argv = messageBoxCommand(message, buttons);
        if (argv.empty()) {
            LOG_WARN("[dialog] no message box here (install zenity or kdialog): %s", message.c_str());
            return std::nullopt;
        }
        std::vector<char*> av;
        for (const auto& a : argv) av.push_back(const_cast<char*>(a.c_str()));
        av.push_back(nullptr);
        posix_spawn_file_actions_t files;
        posix_spawn_file_actions_init(&files);
        posix_spawn_file_actions_addopen(&files, 1, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&files, 2, "/dev/null", O_WRONLY, 0);
        pid_t pid = -1;
        const int rc = ::posix_spawn(&pid, av[0], &files, nullptr, av.data(), environ);
        posix_spawn_file_actions_destroy(&files);
        if (rc != 0) {
            LOG_WARN("[dialog] cannot run %s: %s", av[0], std::strerror(rc));
            return std::nullopt;
        }
        int status = 0;
        for (;;) {
            const pid_t r = ::waitpid(pid, &status, WNOHANG);
            if (r == pid) break;
            if (r < 0 && errno != EINTR) return std::nullopt;
            if (givenUp()) {
                ::kill(pid, SIGTERM);
                while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
                return false;
            }
            windowSystem().pumpEvents();
            std::this_thread::sleep_for(kWaitStep);
        }
        // 0 is OK, 1 Cancel or closed; anything else never showed.
        const int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        if (code == 0) return true;
        if (code == 1) return false;
        LOG_WARN("[dialog] %s could not show a message box (%d): %s", av[0], code, message.c_str());
        return std::nullopt;
    }

    bool fileDialog(Window*, const FileDialogRequest& request, std::vector<std::string>& picked,
                    std::string& refusal) override {
        PortalDialog dialog(request);
        bool ok = false;
        while (!dialog.poll(ok, picked, refusal)) {
            if (givenUp()) {
                LOG_INFO("dialog: closed as a cancel");
                dialog.close();
                picked.clear();
                return true;
            }
            windowSystem().pumpEvents();
            std::this_thread::sleep_for(kWaitStep);
        }
        return ok;
    }

    std::unique_ptr<PendingFileDialog> openFileDialog(Window*, const FileDialogRequest& request) override {
        return std::make_unique<PortalDialog>(request);
    }

    // cancelOpen is the default nothing: the waits above see
    // Dialogs::blockingCancelRequested() within kWaitStep and close the
    // dialog from the thread that owns its connection.
};

}  // namespace

DialogBackend& linuxDialogs() {
    static LinuxDialogs d;
    return d;
}

}  // namespace bro::platform
