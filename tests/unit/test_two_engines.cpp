// Engines one after another in one process, each with an app: a new one has a
// realm, a page, timers and storage of its own, with nothing of the last one's,
// and finds what the first of its app stored. Two at once are refused.
#include "bronze_host/host_runtime_bridge.h"
#include "engine/control.h"
#include "engine/engine.h"
#include "engine/launcher.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
using bro::engine::Engine;

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what) {
    if (ok) return;
    ++g_failures;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
}

void makeApp(const fs::path& dir, const std::string& name) {
    fs::create_directories(dir);
    std::ofstream(dir / "bro.json") << R"({"name": ")" << name << R"(", "id": "test.two-engines.)" << name << "\"}\n";
    std::ofstream(dir / "index.html") << "<!DOCTYPE html><title>" << name << "</title><div id=\"who\">" << name
        << "</div><script>\n"
           "globalThis.who = document.getElementById('who').textContent;\n"
           "globalThis.ticks = 0;\n"
           "setInterval(() => { ticks++; }, 100);\n"
           "globalThis.db = (work) => new Promise((resolve, reject) => {\n"
           "  const open = indexedDB.open('shared-name', 1);\n"
           "  open.onupgradeneeded = () => open.result.createObjectStore('kept');\n"
           "  open.onerror = () => reject(open.error);\n"
           "  open.onsuccess = () => {\n"
           "    const db = open.result;\n"
           "    const tx = db.transaction('kept', 'readwrite');\n"
           "    let value;\n"
           "    try {\n"
           "      const request = work(tx.objectStore('kept'));\n"
           "      request.onsuccess = () => { value = request.result; };\n"
           "    } catch (e) {\n"
           "      tx.abort();\n"
           "      db.close();\n"
           "      reject(e);\n"
           "      return;\n"
           "    }\n"
           "    tx.oncomplete = () => { db.close(); resolve(value); };\n"
           "    tx.onabort = () => { db.close(); reject(tx.error || new Error('aborted')); };\n"
           "  };\n"
           "});\n"
           "</script>\n";
}

void setEnv(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());  // (empty: removes it)
#else
    if (value.empty()) unsetenv(name);
    else setenv(name, value.c_str(), 1);
#endif
}

// Each app's data goes where an app's does, by its id, but under `home`: a
// scratch profile (BRO_APP_HOME) would be one place for both.
void keepDataUnder(const fs::path& home) {
    setEnv("BRO_APP_HOME", "");
    for (const char* name : {"APPDATA", "LOCALAPPDATA", "HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME",
                             "XDG_STATE_HOME"})
        setEnv(name, home.string());
}

std::unique_ptr<Engine> start(const fs::path& dir) {
    bro::engine::EngineConfig config;
    if (!bro::engine::resolveLaunchTarget(dir.string(), config)) {
        std::fprintf(stderr, "FAIL: no app at %s\n", dir.string().c_str());
        std::exit(1);
    }
    bro::engine::publishLaunchEnv(config);
    config.displayMode = bro::engine::DisplayMode::Headless;
    config.noGpu = true;
    config.showSplash = false;
    config.graphics.width = 320;
    config.graphics.height = 240;
    auto engine = std::make_unique<Engine>(config);
    engine->run();
    engine->flush();
    return engine;
}

// The value of an expression in an engine's page, as text; a promise's when it settles.
std::string eval(Engine& engine, const std::string& code) {
    struct Answer {
        bool done = false;
        std::string text;
    };
    auto answer = std::make_shared<Answer>();
    engine.control().dispatch({"eval", code}, [answer](bool ok, std::string text) {
        answer->text = ok ? std::move(text) : "threw: " + text;
        answer->done = true;
    });
    for (int i = 0; !answer->done && i < 1000; ++i) engine.advanceTime(1);
    return answer->done ? answer->text : "did not settle";
}

void expect(Engine& engine, const std::string& code, const std::string& want, const std::string& what) {
    const std::string got = eval(engine, code);
    check(got == want, what + ": " + code + " is '" + got + "', not '" + want + "'");
}

}  // namespace

int main() {
    bro::bronze_host::registerHostRuntimeBridge();
    const fs::path root = fs::absolute("two_engines");   // (each run has a directory of its own)
    keepDataUnder(root / "home");
    makeApp(root / "one", "one");
    makeApp(root / "two", "two");
    std::ofstream(root / "one" / "only_in_one.txt") << "one-only";

    {
        auto one = start(root / "one");
        expect(*one, "who + document.title", "oneone", "the first engine's page");
        expect(*one, "globalThis.mark = 1; Array.prototype.marked = 1; 'set'", "set", "a change to the realm");
        one->advanceTime(1000);
        check(std::atoi(eval(*one, "ticks").c_str()) >= 9, "its timers run");
        expect(*one, "db((s) => s.put('from one', 'k')).then(() => 'put')", "put", "a database write");
        expect(*one, "new Promise((r, j) => { const q = indexedDB.open('shared-name', 1); q.onsuccess = () => { globalThis.held = q.result; r('open'); }; q.onerror = () => j(q.error); })", "open", "an unclosed database connection");
        expect(*one, "localStorage.setItem('k', 'one'); 'set'", "set", "a storage write");
        expect(*one, "String(require('fs').existsSync('only_in_one.txt'))", "true", "engine one fs base path");
        expect(*one, "fetch('only_in_one.txt').then(r => r.status === 200 ? r.text() : String(r.status))", "one-only", "engine one fetch base path");

        // A second beside it is refused, and changes nothing for it.
        bool refused = false;
        try {
            bro::engine::EngineConfig config;
            config.displayMode = bro::engine::DisplayMode::Headless;
            config.noGpu = true;
            Engine second(config);
        } catch (const std::logic_error&) {
            refused = true;
        }
        check(refused, "a second Engine beside a live one is refused");
        expect(*one, "who + mark", "one1", "the first engine after that");
    }
    {
        // Another app, in the engine after it.
        auto two = start(root / "two");
        expect(*two, "who + document.title + document.getElementById('who').textContent", "twotwotwo", "the second engine's page");
        expect(*two, "typeof mark + typeof [].marked", "undefinedundefined", "the first one's globals");
        two->advanceTime(1000);
        const int ticks = std::atoi(eval(*two, "ticks").c_str());
        check(ticks >= 9 && ticks <= 12, "only its own timers run: " + std::to_string(ticks) + " ticks in a second");
        expect(*two, "db((s) => s.get('k')).then(String)", "undefined", "the other app's database");
        expect(*two, "String(localStorage.getItem('k'))", "null", "the other app's storage");
        expect(*two, "String(require('fs').existsSync('only_in_one.txt'))", "false", "engine one fs base path leaked");
        expect(*two, "fetch('only_in_one.txt').then(r => r.status === 200 ? r.text() : String(r.status))", "404", "engine one fetch base path leaked");
    }
    {
        // And the first app again.
        auto one = start(root / "one");
        expect(*one, "who + typeof mark", "oneundefined", "the first app started again");
        expect(*one, "db((s) => s.get('k'))", "from one", "what it kept in its database");
        expect(*one, "new Promise((r, j) => { const q = indexedDB.open('shared-name', 2); q.onupgradeneeded = () => {}; q.onsuccess = () => { const v = q.result.version; q.result.close(); r(String(v)); }; q.onerror = () => j(q.error); q.onblocked = () => j(new Error('blocked')); })", "2", "upgrading after the first engine left a connection open");
        expect(*one, "String(localStorage.getItem('k'))", "one", "and in its storage");
    }

    if (g_failures == 0) std::printf("test_two_engines OK\n");
    return g_failures == 0 ? 0 : 1;
}
