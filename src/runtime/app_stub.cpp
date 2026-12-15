// bro-app-stub: the executable every installed app's own is a copy of
// (engine/app_exe.h, docs/apps.md "The app's executable").
//
// It is built once with bro and shipped beside the engine library. `bro
// --install` copies it, names the copy for the app, and stamps the identity
// block below in place (and on Windows its icon and version resources). It
// links nothing of bro's: it loads the engine library the block names and
// calls bro_run_app with the block, which runs the app in this process.
//
// Loading the library at run time (rather than linking it) is what lets the
// copy live anywhere — with the app, not beside bro — and still find the one
// engine every bro process maps. When the library is gone or speaks another
// entry ABI, the stub runs the app as a folder under the stock bro the block
// names, so an app's executable never fails to start for want of the
// matching engine.
//
// Nothing here may grow a second copy of the marker: the installer finds the
// block by searching the file for it and refuses a file with two.

#include "engine/app_exe.h"
#include "runtime/bro_entry.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace {

constexpr size_t kCapacity = bro::engine::kAppExeIdentityCapacity;
constexpr size_t kMarker = bro::engine::kAppExeMarkerSize;

// The block. volatile: the compiler may not assume it still holds what it
// was compiled with, because the installer rewrites it in the file.
volatile const char kIdentity[kCapacity] = "BRO\x01" "APP-IDENTITY-BLOCK-v1\x01......";

constexpr bool sameMarker(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (a[i] != b[i]) return false;
    return true;
}
static_assert(sameMarker("BRO\x01" "APP-IDENTITY-BLOCK-v1\x01......", bro::engine::kAppExeMarker, kMarker),
              "the stub's marker must be app_exe.h's");

using AbiFn = uint32_t (*)();
using AppMainFn = int (*)(int, char**, const char*, size_t);

std::string field(const std::string& text, const char* key) {
    const std::string k = std::string(key) + "=";
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        if (text.compare(pos, k.size(), k) == 0) return text.substr(pos + k.size(), end - pos - k.size());
        pos = end + 1;
    }
    return {};
}

#ifdef _WIN32
std::wstring wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

std::wstring quote(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    size_t bs = 0;
    for (wchar_t c : a) {
        if (c == L'\\') { ++bs; continue; }
        if (c == L'"') out.append(bs * 2 + 1, L'\\');
        else out.append(bs, L'\\');
        bs = 0;
        out += c;
    }
    out.append(bs * 2, L'\\');
    return out + L"\"";
}

void fail(const std::string& msg) {
    std::fprintf(stderr, "%s\n", msg.c_str());
    MessageBoxW(nullptr, wide(msg).c_str(), L"bro", MB_OK | MB_ICONERROR);
}
#else
void fail(const std::string& msg) { std::fprintf(stderr, "%s\n", msg.c_str()); }
#endif

#ifdef __linux__
// bronze's shared runtime keeps its thread-locals in the initial-exec model
// (STATIC_TLS: a read is one instruction off the thread pointer), which a
// library loaded at startup may do and a dlopen'd one may not: glibc has a
// few hundred bytes of static TLS to spare after startup, the runtime needs
// hundreds of KB, and the dlopen fails. So the stub runs itself once more
// with the engine in LD_PRELOAD, where it loads with the executable, and the
// dlopen below finds it loaded. The launcher's LD_PRELOAD is put back first
// thing, so nothing the app starts inherits the engine.
constexpr const char* kPreloadVar = "BRO_APP_STUB_PRELOAD";

void preloadEngine(const std::string& libbro, char** argv) {
    if (const char* saved = std::getenv(kPreloadVar)) {
        // "=" then the launcher's own value, or nothing for none.
        const std::string prev = saved[0] == '=' ? saved + 1 : "";
        if (saved[0] == '=') setenv("LD_PRELOAD", prev.c_str(), 1);
        else unsetenv("LD_PRELOAD");
        unsetenv(kPreloadVar);
        return;
    }
    // LD_PRELOAD splits on spaces and colons; such a path, or no engine
    // there, goes to the dlopen as it is (and from there to the stock bro).
    if (libbro.empty() || libbro.find_first_of(" :") != std::string::npos || access(libbro.c_str(), R_OK) != 0)
        return;
    const char* rawPrev = std::getenv("LD_PRELOAD");
    const bool hadPrev = rawPrev != nullptr;
    const std::string prevCopy = hadPrev ? std::string(rawPrev) : std::string();
    setenv(kPreloadVar, hadPrev ? (std::string("=") + prevCopy).c_str() : "-", 1);
    setenv("LD_PRELOAD", !prevCopy.empty() ? (libbro + ":" + prevCopy).c_str() : libbro.c_str(), 1);
    execv("/proc/self/exe", argv);
    // Not re-run: as we were.
    if (hadPrev) setenv("LD_PRELOAD", prevCopy.c_str(), 1);
    else unsetenv("LD_PRELOAD");
    unsetenv(kPreloadVar);
}
#endif

}  // namespace

int main(int argc, char** argv) {
    char block[kCapacity];
    for (size_t i = 0; i < kCapacity; ++i) block[i] = kIdentity[i];
    block[kCapacity - 1] = '\0';
    const std::string text(block + kMarker);
    if (text.empty()) {
        fail("bro-app-stub: this is the template app executables are made from; `bro --install <app>` builds one");
        return 2;
    }
    const std::string libbro = field(text, "libbro");
    const std::string bro = field(text, "bro");
    const std::string app = field(text, "app");

    std::string why;
#ifdef _WIN32
    // An absolute path with LOAD_WITH_ALTERED_SEARCH_PATH: the library's own
    // dependencies (bronze's runtime) are found beside it.
    HMODULE lib = LoadLibraryExW(wide(libbro).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (lib) {
        auto abi = reinterpret_cast<AbiFn>(GetProcAddress(lib, "bro_entry_abi"));
        auto appMain = reinterpret_cast<AppMainFn>(GetProcAddress(lib, "bro_run_app"));
        if (abi && appMain && abi() == BRO_ENTRY_ABI) return appMain(argc, argv, text.c_str(), text.size());
        FreeLibrary(lib);
        why = "it speaks another entry ABI";
    } else {
        why = "it did not load (error " + std::to_string(GetLastError()) + ")";
    }
    // The folder under the stock bro, this launch's arguments after `--`.
    std::wstring cmd = quote(wide(bro)) + L" " + quote(wide(app));
    int n = 0;
    if (LPWSTR* w = CommandLineToArgvW(GetCommandLineW(), &n)) {
        bool hasDashDash = false;
        for (int i = 1; i < n; ++i) {
            if (std::wcscmp(w[i], L"--") == 0) { hasDashDash = true; break; }
        }
        if (n > 1 && !hasDashDash) cmd += L" --";
        for (int i = 1; i < n; ++i) cmd += L" " + quote(w[i]);
        LocalFree(w);
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        return static_cast<int>(code);
    }
    fail("bro: cannot use the engine " + libbro + " (" + why + ") or start " + bro +
         " (error " + std::to_string(GetLastError()) + "). Reinstall the app with `bro --install`.");
    return 127;
#else
#ifdef __linux__
    preloadEngine(libbro, argv);
#endif
    // RTLD_GLOBAL: the engine's symbols are the process's, as when an
    // executable links it.
    void* lib = dlopen(libbro.c_str(), RTLD_NOW | RTLD_GLOBAL);
    if (lib) {
        auto abi = reinterpret_cast<AbiFn>(dlsym(lib, "bro_entry_abi"));
        auto appMain = reinterpret_cast<AppMainFn>(dlsym(lib, "bro_run_app"));
        if (abi && appMain && abi() == BRO_ENTRY_ABI) return appMain(argc, argv, text.c_str(), text.size());
        dlclose(lib);
        why = "it speaks another entry ABI";
    } else {
        const char* e = dlerror();
        why = e ? e : "it did not load";
    }
    std::vector<std::string> args{bro, app};
    bool hasDashDash = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--") == 0) { hasDashDash = true; break; }
    }
    if (argc > 1 && !hasDashDash) args.emplace_back("--");
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    std::vector<char*> av;
    for (auto& a : args) av.push_back(a.data());
    av.push_back(nullptr);
    std::fprintf(stderr, "bro: cannot use the engine %s (%s); running %s under %s\n", libbro.c_str(), why.c_str(),
                 app.c_str(), bro.c_str());
    execv(bro.c_str(), av.data());
    fail("bro: cannot start " + bro + " (" + std::strerror(errno) + "). Reinstall the app with `bro --install`.");
    return 127;
#endif
}
