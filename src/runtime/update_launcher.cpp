// bro-launcher: the executable a person starts for an app that updates itself
// (docs/apps.md, "Updates"; engine/update_layout.h). It starts one of the
// versions beside it and hands on its arguments. A version fetched since is
// started and watched: once it has shown its first frame it is the one from
// then on, and if it ends before that with an error, it is refused and the one
// before is started again. The launcher is never replaced by an update, so it
// does as little as it can, and links nothing of bro's.

#include "engine/update_layout.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace bro::engine;

namespace {

fs::path u8path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

// As CommandLineToArgvW reads it back.
void quote(std::wstring& line, const std::wstring& arg) {
    line += L" \"";
    size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
        } else {
            if (c == L'"') line.append(slashes + 1, L'\\');
            slashes = 0;
        }
        line += c;
    }
    line.append(slashes, L'\\');
    line += L'"';
}

HANDLE start(const fs::path& exe, const std::vector<std::wstring>& args) {
    std::wstring line = L"\"" + exe.wstring() + L"\"";
    for (const std::wstring& a : args) quote(line, a);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) return nullptr;
    // The one started may put its window before others, as this one may.
    AllowSetForegroundWindow(pi.dwProcessId);
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

// Whether a copy of any version runs: each holds the file open.
bool copyRuns(const fs::path& versions) {
    HANDLE h = CreateFileW((versions / kUpdateRunningLock).c_str(), GENERIC_READ, 0, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION;
}

int say(const std::wstring& what) {
    wchar_t quiet[4];
    if (!GetEnvironmentVariableW(L"BRO_NO_DIALOGS", quiet, 4)) MessageBoxW(nullptr, what.c_str(), L"Cannot start", MB_ICONERROR);
    return 1;
}

// Starts the fetched version and stays until it is known to work. True when
// this launch is dealt with.
bool tryReady(const fs::path& versions, UpdateState& state, const std::vector<std::wstring>& args) {
    const fs::path dir = versions / std::to_string(state.ready);
    std::error_code ec;
    // One that cannot find a DLL ends with an error, not a box about it.
    const UINT mode = SetErrorMode(SEM_FAILCRITICALERRORS);
    HANDLE process = start(dir / u8path(state.exe), args);
    SetErrorMode(mode);
    DWORD code = 1;
    while (process) {
        const bool ended = WaitForSingleObject(process, 100) == WAIT_OBJECT_0;
        if (fs::exists(dir / kUpdateStartedFile, ec)) {
            CloseHandle(process);
            state.current = state.ready;
            state.ready = state.tries = 0;
            writeUpdateState(versions, state);
            return true;
        }
        if (ended) {
            GetExitCodeProcess(process, &code);
            CloseHandle(process);
            break;
        }
    }
    // Closed before it showed anything: that is no fault, unless it goes on.
    if (process && code == 0 && ++state.tries < 3) {
        writeUpdateState(versions, state);
        return true;
    }
    state.refused = std::max(state.refused, state.ready);
    state.ready = state.tries = 0;
    writeUpdateState(versions, state);
    return false;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args(argv ? argv + 1 : nullptr, argv ? argv + argc : nullptr);
    if (args.size() >= 2 && args[0] == std::wstring(kUpdateAfterFlag, kUpdateAfterFlag + strlen(kUpdateAfterFlag))) {
        if (HANDLE before = OpenProcess(SYNCHRONIZE, FALSE, wcstoul(args[1].c_str(), nullptr, 10))) {
            WaitForSingleObject(before, 60000);
            CloseHandle(before);
        }
        args.erase(args.begin(), args.begin() + 2);
    }

    std::vector<wchar_t> self(32768);
    GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size()));
    const fs::path root = fs::path(self.data()).parent_path(), versions = root / kUpdateVersionsDir;
    UpdateState state;
    if (!readUpdateState(versions, state) || state.exe.empty())
        return say(L"The folder \"versions\" beside this program is missing or damaged. Please unpack the program again.");

    // Not beside a running copy: a second one may be handed on to the first
    // and end, which says nothing of the version.
    if (state.ready > state.current && !copyRuns(versions) && tryReady(versions, state, args)) return 0;

    HANDLE process = start(versions / std::to_string(state.current) / u8path(state.exe), args);
    if (!process) return say(L"The program's files in \"versions\" are missing. Please unpack the program again.");
    CloseHandle(process);
    return 0;
}
