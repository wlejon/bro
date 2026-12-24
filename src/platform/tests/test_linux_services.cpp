// bro_linux_services_test: the services of a Linux desktop (platform/linux):
// batteries from a made-up sysfs, languages from an environment, file dialogs
// against a portal of the test's own on a private session bus, and message
// boxes through a stand-in zenity. Nothing reaches the user's session: the
// test runs itself again under dbus-run-session.
#include "platform/dialogs.h"
#include "platform/linux/linux_services.h"
#include "platform/linux/uri_list.h"
#include "platform/preferred_locales.h"
#include "util/process_spawn.h"

#if defined(BRO_HAVE_BRODBUS) && BRO_HAVE_BRODBUS
#include <systemd/sd-bus.h>
#endif

#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace bro::platform;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what) {
    if (ok) return;
    std::fprintf(stderr, "FAIL %s\n", what.c_str());
    ++g_failures;
}

std::string joined(const std::vector<std::string>& v) {
    std::string s;
    for (const auto& x : v) s += (s.empty() ? "" : ",") + x;
    return s;
}

void same(const std::string& what, const std::string& got, const std::string& want) {
    check(got == want, what + ": got \"" + got + "\", want \"" + want + "\"");
}

fs::path g_tmp;

using Attributes = std::vector<std::pair<const char*, const char*>>;

PowerInfo powerOf(const char* name, const std::vector<Attributes>& supplies) {
    const fs::path root = g_tmp / name;
    fs::create_directories(root);
    int n = 0;
    for (const auto& s : supplies) {
        const fs::path dir = root / ("S" + std::to_string(n++));
        fs::create_directories(dir);
        for (const auto& [key, value] : s) std::ofstream(dir / key) << value << "\n";
    }
    return readPowerSupplies(root.string());
}

void testPower() {
    using State = PowerInfo::State;
    check(readPowerSupplies((g_tmp / "nowhere").string()).state == State::Unknown, "no sysfs: unknown");
    const Attributes mains = {{"type", "Mains"}, {"online", "1"}};
    check(powerOf("desktop", {mains}).state == State::NoBattery, "mains alone: no battery");
    check(powerOf("mouse", {{{"type", "Battery"}, {"scope", "Device"}, {"capacity", "4"}, {"status", "Discharging"}}})
                  .state == State::NoBattery,
          "a mouse's battery is not the machine's");

    PowerInfo p = powerOf("laptop", {mains,
                                     {{"type", "Battery"}, {"status", "Discharging"}, {"capacity", "50"},
                                      {"energy_now", "25000000"}, {"energy_full", "50000000"}, {"power_now", "10000000"}}});
    check(p.state == State::OnBattery && p.percent == 50 && p.secondsLeft == 9000, "on battery: 50 %, 2.5 h");
    // The kernel's sign for a current out of the battery varies by driver.
    p = powerOf("negative", {{{"type", "Battery"}, {"status", "Discharging"}, {"capacity", "50"},
                              {"charge_now", "2000000"}, {"charge_full", "4000000"}, {"current_now", "-1000000"}}});
    check(p.secondsLeft == 7200, "a negative current");
    p = powerOf("two", {{{"type", "Battery"}, {"status", "Discharging"}, {"capacity", "20"},
                         {"energy_now", "6000000"}, {"energy_full", "30000000"}, {"power_now", "6000000"}},
                        {{"type", "Battery"}, {"status", "Not charging"}, {"capacity", "100"},
                         {"energy_now", "10000000"}, {"energy_full", "10000000"}, {"power_now", "0"}}});
    check(p.state == State::OnBattery && p.percent == 40, "two batteries: charge weighed by size");
    p = powerOf("held", {{{"type", "Battery"}, {"status", "Not charging"}, {"capacity", "80"}}});
    check(p.state == State::Charged && p.percent == 80 && p.secondsLeft == -1, "held at 80 % on mains");
    check(powerOf("charging", {{{"type", "Battery"}, {"status", "Charging"}, {"capacity", "10"}}}).state == State::Charging,
          "charging");
}

void testLocales() {
    auto of = [](const char* language, const char* locale) { return joined(localesFromEnvironment(language, locale)); };
    same("LANG alone", of("", "de_AT.UTF-8@euro"), "de-AT");
    same("LANGUAGE first", of("fr:de_CH:en_US", "en_US.UTF-8"), "fr,de-CH,en-US");
    same("the C locale", of("fr", "C.UTF-8"), "");
    same("nothing set", of("", ""), "");
    same("a trailing colon", of("nb:", "nb_NO"), "nb,nb-NO");
}

void testUris() {
    same("a uri list", joined(pathsFromUriList("# from\r\nfile:///a%20b/%C3%A9.png\r\nhttps://x/y\r\nfile://host/c\n")),
         "/a b/\xC3\xA9.png,/c");
}

// Message boxes: a `zenity` of ours on PATH.
void testMessageBoxes() {
    const fs::path bin = g_tmp / "bin";
    fs::create_directories(bin);
    const std::string path = std::getenv("PATH") ? std::getenv("PATH") : "";
    auto zenity = [&](const std::string& body) {
        std::ofstream(bin / "zenity") << "#!/bin/sh\n" << body << "\n";
        ::chmod((bin / "zenity").c_str(), 0755);
    };
    const fs::path args = g_tmp / "args";
    zenity("printf '%s\\n' \"$@\" > '" + args.string() + "'; exit 0");
    ::setenv("PATH", bin.c_str(), 1);
    check(Dialogs::showConfirm("<b>Delete</b> it?"), "confirm: OK");
    ::setenv("PATH", path.c_str(), 1);
    std::string all, line;
    for (std::ifstream in(args); std::getline(in, line);) all += line + " ";
    same("zenity's arguments", all, "--question --no-markup --title= --text=<b>Delete</b> it? --ok-label=OK --cancel-label=Cancel ");
    ::setenv("PATH", (bin.string() + ":" + path).c_str(), 1);
    zenity("exit 1");
    check(!Dialogs::showConfirm("no"), "confirm: Cancel");
    zenity("exit 255");
    check(!Dialogs::askPermission("may it?").has_value(), "a box that cannot show is no answer");
    // Cancelled from another thread while it is up.
    zenity("exec sleep 60");
    std::thread canceller([] {
        while (!Dialogs::cancelBlocking()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });
    const auto start = std::chrono::steady_clock::now();
    check(!Dialogs::showConfirm("wait"), "a cancelled confirm");
    canceller.join();
    check(std::chrono::steady_clock::now() - start < std::chrono::seconds(20), "the cancel ended the wait");
    ::setenv("PATH", (g_tmp / "empty").c_str(), 1);
    check(!Dialogs::askPermission("may it?").has_value(), "no zenity, no kdialog: no answer");
    ::setenv("PATH", path.c_str(), 1);
}

#if defined(BRO_HAVE_BRODBUS) && BRO_HAVE_BRODBUS

// A portal: answers FileChooser calls as `mode` says and notes what it was
// asked. It runs on a thread with a connection of its own.
class FakePortal {
public:
    enum class Mode { Answer, Cancel, Silent, Refuse };
    std::atomic<Mode> mode{Mode::Answer};
    std::atomic<int> closed{0};
    std::atomic<int> asked{0};
    std::string dump;  // the last request; read between calls

    FakePortal() {
        std::atomic<bool> ready{false};
        thread_ = std::thread([this, &ready] {
            sd_bus* bus = nullptr;
            sd_bus_open_user(&bus);
            sd_bus_add_filter(bus, nullptr, &FakePortal::onMessage, this);
            sd_bus_request_name(bus, "org.freedesktop.portal.Desktop", 0);
            ready = true;
            while (!stop_) {
                while (sd_bus_process(bus, nullptr) > 0) {}
                sd_bus_wait(bus, 5000);
            }
            sd_bus_flush_close_unref(bus);
        });
        while (!ready) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ~FakePortal() {
        stop_ = true;
        thread_.join();
    }

private:
    // The message's body as text: enough to say what was asked for.
    static void append(sd_bus_message* m, std::string& out) {
        char type = 0;
        const char* contents = nullptr;
        while (sd_bus_message_peek_type(m, &type, &contents) > 0) {
            if (type == 'a' && std::string(contents) == "y") {
                const void* p = nullptr;
                size_t n = 0;
                sd_bus_message_read_array(m, 'y', &p, &n);
                out += "'" + std::string(static_cast<const char*>(p), n ? n - 1 : 0) + "' ";
            } else if (type == 'a' || type == 'v' || type == 'r' || type == 'e') {
                const std::string inner = contents;
                sd_bus_message_enter_container(m, type, inner.c_str());
                append(m, out);
                sd_bus_message_exit_container(m);
            } else if (type == 's' || type == 'o') {
                const char* s = nullptr;
                sd_bus_message_read_basic(m, type, &s);
                out += std::string(s) + " ";
            } else {
                union { uint32_t u; int b; uint64_t x; } v{};
                sd_bus_message_read_basic(m, type, &v);
                out += std::to_string(v.u) + " ";
            }
        }
    }

    static int onMessage(sd_bus_message* m, void* data, sd_bus_error*) {
        auto* self = static_cast<FakePortal*>(data);
        sd_bus* bus = sd_bus_message_get_bus(m);
        if (sd_bus_message_is_method_call(m, "org.freedesktop.portal.Request", "Close")) {
            ++self->closed;
            return sd_bus_reply_method_return(m, "");
        }
        if (!sd_bus_message_is_method_call(m, "org.freedesktop.portal.FileChooser", nullptr)) return 0;
        ++self->asked;
        std::string body = std::string(sd_bus_message_get_member(m)) + " ";
        append(m, body);
        if (self->mode == Mode::Refuse)
            return sd_bus_reply_method_errorf(m, SD_BUS_ERROR_FAILED, "no backend");
        const std::string key = "handle_token ";
        const size_t at = body.find(key) + key.size();
        const std::string token = body.substr(at, body.find(' ', at) - at);
        body.replace(at, token.size(), "T");
        self->dump = body;
        std::string sender = sd_bus_message_get_sender(m);
        sender.erase(0, 1);
        for (char& c : sender)
            if (c == '.') c = '_';
        const std::string handle = "/org/freedesktop/portal/desktop/request/" + sender + "/" + token;
        // The answer ahead of the reply: a client that listens only once it
        // has the handle misses it.
        if (self->mode == Mode::Answer)
            sd_bus_emit_signal(bus, handle.c_str(), "org.freedesktop.portal.Request", "Response", "ua{sv}", 0u, 2,
                               "choices", "s", "x", "uris", "as", 2, "file:///tmp/a%20b.png", "file:///tmp/c.jpg");
        else if (self->mode == Mode::Cancel)
            sd_bus_emit_signal(bus, handle.c_str(), "org.freedesktop.portal.Request", "Response", "ua{sv}", 1u, 0);
        return sd_bus_reply_method_return(m, "o", handle.c_str());
    }

    std::thread thread_;
    std::atomic<bool> stop_{false};
};

void testFileDialogs() {
    std::vector<std::string> picked;
    std::string refusal;
    check(!Dialogs::showOpenFileDialog("", false, picked, refusal) && !refusal.empty(), "no portal: a refusal");

    FakePortal portal;
    refusal.clear();
    check(Dialogs::showOpenFileDialog("Images|png;7z|All|*", true, picked, refusal), "open: " + refusal);
    same("picked", joined(picked), "/tmp/a b.png,/tmp/c.jpg");
    same("open's request", portal.dump,
         "OpenFile  Open File handle_token T multiple 1 filters Images 0 *.[pP][nN][gG] 0 *.7[zZ] All 0 * ");

    picked.clear();
    check(Dialogs::showOpenFolderDialog("/usr/share", false, picked, refusal), "folder: " + refusal);
    same("folder's request", portal.dump, "OpenFile  Select Folder handle_token T directory 1 current_folder '/usr/share' ");

    std::optional<std::string> saved;
    check(Dialogs::showSaveFileDialog("", "/tmp/out.txt", saved, refusal), "save: " + refusal);
    same("saved", saved.value_or("(none)"), "/tmp/a b.png");
    same("save's request", portal.dump, "SaveFile  Save File handle_token T current_name out.txt current_folder '/tmp' ");

    portal.mode = FakePortal::Mode::Cancel;
    picked.clear();
    check(Dialogs::showOpenFileDialog("", false, picked, refusal) && picked.empty(), "a cancel picks nothing");

    portal.mode = FakePortal::Mode::Refuse;
    refusal.clear();
    check(!Dialogs::showOpenFileDialog("", false, picked, refusal) && refusal.find("no backend") != std::string::npos,
          "a refusal says why: " + refusal);

    // Cancelled from another thread: the dialog itself is closed.
    portal.mode = FakePortal::Mode::Silent;
    std::thread canceller([] {
        while (!Dialogs::cancelBlocking()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });
    check(Dialogs::showOpenFileDialog("", false, picked, refusal) && picked.empty(), "a cancelled dialog");
    canceller.join();
    check(portal.closed == 1, "the cancel closed the portal's dialog");

    // Without blocking, and dropped while it is still up.
    portal.mode = FakePortal::Mode::Answer;
    bool done = false;
    Dialogs::openFileDialogAsync("", false, [&](bool ok, std::vector<std::string> paths, std::string) {
        done = ok && paths.size() == 2;
    });
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!done && std::chrono::steady_clock::now() < until) {
        Dialogs::pumpAsync();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(done, "an async dialog's answer");
}

#endif

}  // namespace

int main(int, char** argv) {
    std::string err;
    if (!std::getenv("BRO_TEST_PRIVATE_BUS")) {
        ::setenv("BRO_TEST_PRIVATE_BUS", "1", 1);
        if (const std::string run = bro::util::findOnPath("dbus-run-session"); !run.empty()) {
            // A bus that starts no services: the desktop's own portal would
            // answer in place of the test's.
            const std::string config = "/tmp/bro-services-bus." + std::to_string(::getpid()) + ".conf";
            std::ofstream(config) << "<busconfig><type>session</type><listen>unix:tmpdir=/tmp</listen>"
                                     "<policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/>"
                                     "<allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>\n";
            const int rc = bro::util::runAndWait({run, "--config-file=" + config, "--", fs::absolute(argv[0]).string()}, err);
            ::unlink(config.c_str());
            return rc;
        }
        std::printf("no dbus-run-session: file dialogs not tested\n");
        ::unsetenv("DBUS_SESSION_BUS_ADDRESS");
        ::setenv("BRO_TEST_PRIVATE_BUS", "0", 1);
    }
    char dir[] = "/tmp/bro-services.XXXXXX";
    if (!::mkdtemp(dir)) return 1;
    g_tmp = dir;
    Dialogs::setInteractive(true);

    testPower();
    testLocales();
    testUris();
    testMessageBoxes();
#if defined(BRO_HAVE_BRODBUS) && BRO_HAVE_BRODBUS
    if (std::string(std::getenv("BRO_TEST_PRIVATE_BUS")) == "1") testFileDialogs();
#endif

    std::error_code ec;
    fs::remove_all(g_tmp, ec);
    if (g_failures) return 1;
    std::printf("bro_linux_services_test: all passed\n");
    return 0;
}
