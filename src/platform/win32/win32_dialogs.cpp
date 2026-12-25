// Native dialogs on Windows: MessageBox, and the shell's file dialog
// (IFileDialog) on a thread of its own, so the app runs on while it is up.
// The dialog is owned by the window, which takes no input meanwhile.
#include "platform/desktop_platform.h"
#include "platform/dialogs.h"
#include "platform/win32/win32_window.h"
#include "util/interrupt.h"
#include "util/log.h"

#include <commctrl.h>
#include <shobjidl.h>
#include <shlobj.h>

#include <atomic>
#include <filesystem>
#include <memory>
#include <thread>

namespace bro::platform::win32 {

namespace {

HWND ownerOf(Window* parent) {
    // An owner that is never shown would leave the dialog behind everything.
    HWND hwnd = parent ? static_cast<HWND>(parent->nativeHandle().hwnd) : nullptr;
    return hwnd && IsWindowVisible(hwnd) ? hwnd : nullptr;
}

// Every dialog this process has up, closed as its Cancel would.
void closeOpenDialogs() {
    EnumWindows([](HWND hwnd, LPARAM) -> BOOL {
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        wchar_t cls[16] = {};
        if (pid == GetCurrentProcessId() && IsWindowVisible(hwnd) && GetClassNameW(hwnd, cls, 16) &&
            wcscmp(cls, L"#32770") == 0)
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        return TRUE;
    }, 0);
}

template <class T>
struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
    T** out() { return &p; }
};

// What the dialog's thread and its caller share; the last of them frees it.
struct Answer {
    std::atomic<bool> done{false};
    std::atomic<bool> abandoned{false};
    bool ok = false;
    std::vector<std::string> picked;
    std::string refusal;
};

std::string failed(const char* what, HRESULT hr) {
    char text[96];
    std::snprintf(text, sizeof text, "file dialog refused: %s failed (0x%08lx)", what, static_cast<unsigned long>(hr));
    return text;
}

void setFolder(IFileDialog* dialog, const std::filesystem::path& folder) {
    Com<IShellItem> item;
    if (!folder.empty() && SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(item.out()))))
        dialog->SetFolder(item.p);
}

void pathOf(IShellItem* item, std::vector<std::string>& out) {
    PWSTR path = nullptr;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
        out.push_back(desktop::wideToUtf8(path));
        CoTaskMemFree(path);
    }
}

void runFileDialog(HWND owner, const DialogBackend::FileDialogRequest& request, Answer& answer) {
    using Kind = DialogBackend::FileDialogKind;
    const bool save = request.kind == Kind::SaveFile;
    Com<IFileDialog> dialog;
    HRESULT hr = CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(dialog.out()));
    if (FAILED(hr)) {
        answer.refusal = failed("CoCreateInstance", hr);
        return;
    }
    FILEOPENDIALOGOPTIONS options = 0;
    dialog->GetOptions(&options);
    options |= FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR;
    if (request.kind == Kind::OpenFolder) options |= FOS_PICKFOLDERS;
    if (request.allowMultiple && !save) options |= FOS_ALLOWMULTISELECT;
    dialog->SetOptions(options);

    // "png;jpg" is "*.png;*.jpg" here.
    std::vector<std::pair<std::wstring, std::wstring>> filters;
    std::wstring firstExtension;
    for (const auto& f : request.filters) {
        std::string spec;
        for (size_t at = 0; at <= f.pattern.size();) {
            const size_t end = std::min(f.pattern.find(';', at), f.pattern.size());
            const std::string ext = f.pattern.substr(at, end - at);
            if (!spec.empty()) spec += ';';
            spec += ext == "*" ? "*.*" : "*." + ext;
            if (firstExtension.empty() && ext != "*") firstExtension = desktop::utf8ToWide(ext);
            at = end + 1;
        }
        filters.emplace_back(desktop::utf8ToWide(f.name), desktop::utf8ToWide(spec));
    }
    if (!filters.empty() && request.kind != Kind::OpenFolder) {
        std::vector<COMDLG_FILTERSPEC> specs;
        for (const auto& [name, spec] : filters) specs.push_back({name.c_str(), spec.c_str()});
        dialog->SetFileTypes(static_cast<UINT>(specs.size()), specs.data());
        // A name typed without an extension gets the chosen filter's.
        if (save && !firstExtension.empty()) dialog->SetDefaultExtension(firstExtension.c_str());
    }

    if (!request.defaultLocation.empty()) {
        std::filesystem::path at(desktop::utf8ToWide(request.defaultLocation));
        at.make_preferred();
        std::error_code ec;
        if (save && !std::filesystem::is_directory(at, ec)) {
            if (at.has_parent_path()) setFolder(dialog.p, std::filesystem::absolute(at.parent_path(), ec));
            dialog->SetFileName(at.filename().c_str());
        } else {
            setFolder(dialog.p, std::filesystem::absolute(at, ec));
        }
    }

    if (answer.abandoned.load()) return;
    hr = dialog->Show(owner);
    if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        answer.ok = true;
        return;
    }
    if (FAILED(hr)) {
        answer.refusal = failed("IFileDialog::Show", hr);
        return;
    }
    answer.ok = true;
    Com<IFileOpenDialog> open;
    Com<IShellItemArray> items;
    DWORD count = 0;
    if (!save && SUCCEEDED(dialog->QueryInterface(IID_PPV_ARGS(open.out()))) &&
        SUCCEEDED(open->GetResults(items.out())) && SUCCEEDED(items->GetCount(&count))) {
        for (DWORD i = 0; i < count; ++i) {
            Com<IShellItem> item;
            if (SUCCEEDED(items->GetItemAt(i, item.out()))) pathOf(item.p, answer.picked);
        }
        return;
    }
    Com<IShellItem> item;
    if (SUCCEEDED(dialog->GetResult(item.out()))) pathOf(item.p, answer.picked);
}

class PendingDialog final : public DialogBackend::PendingFileDialog {
public:
    PendingDialog(HWND owner, const DialogBackend::FileDialogRequest& request) : answer_(std::make_shared<Answer>()) {
        std::thread([owner, request, answer = answer_] {
            const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            if (FAILED(com)) answer->refusal = failed("CoInitializeEx", com);
            else {
                runFileDialog(owner, request, *answer);
                CoUninitialize();
            }
            answer->done.store(true, std::memory_order_release);
        }).detach();
    }
    ~PendingDialog() override { answer_->abandoned.store(true); }

    bool done() const { return answer_->done.load(std::memory_order_acquire); }
    bool poll(bool& ok, std::vector<std::string>& picked, std::string& refusal) override {
        if (!done()) return false;
        ok = answer_->ok;
        picked = answer_->picked;
        refusal = answer_->refusal;
        if (!ok) LOG_WARN("dialog: %s", refusal.c_str());
        return true;
    }

private:
    std::shared_ptr<Answer> answer_;
};

// A message box whose buttons say what they do (MessageBox has only its own
// words): the message's first paragraph is its headline. nullopt where there is
// none: Common Controls 6 has it, which a host's manifest may not ask for, so
// it is looked up rather than linked.
std::optional<bool> taskDialog(HWND owner, const std::wstring& title, const std::string& message,
                               const DialogBackend::Buttons& buttons) {
    const HMODULE controls = LoadLibraryW(L"comctl32.dll");
    const auto show = controls ? reinterpret_cast<decltype(&TaskDialogIndirect)>(
                                     GetProcAddress(controls, "TaskDialogIndirect"))
                               : nullptr;
    if (!show) return std::nullopt;
    const size_t end = message.find("\n\n");
    const std::wstring head = desktop::utf8ToWide(message.substr(0, end));
    const std::wstring rest = end == std::string::npos ? L"" : desktop::utf8ToWide(message.substr(end + 2));
    const std::wstring yes = desktop::utf8ToWide(buttons.yes), no = desktop::utf8ToWide(buttons.no);
    constexpr int kYes = 100, kNo = 101;
    const TASKDIALOG_BUTTON choices[] = {{kYes, yes.c_str()}, {kNo, no.c_str()}};
    TASKDIALOGCONFIG config = {sizeof config};
    config.hwndParent = owner;
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW | TDF_SIZE_TO_CONTENT;
    config.pszWindowTitle = title.c_str();
    config.pszMainInstruction = head.c_str();
    config.pszContent = rest.empty() ? nullptr : rest.c_str();
    config.cButtons = no.empty() ? 1 : 2;
    config.pButtons = choices;
    config.nDefaultButton = kYes;
    int pressed = 0;
    const HRESULT hr = show(&config, &pressed, nullptr, nullptr);
    if (FAILED(hr)) {
        LOG_WARN("[dialog] task dialog failed (0x%08lx)", static_cast<unsigned long>(hr));
        return std::nullopt;
    }
    return pressed == kYes;
}

class Win32Dialogs final : public DialogBackend {
public:
    std::optional<bool> messageBox(Window* parent, const std::string& message, const Buttons& buttons) override {
        HWND owner = ownerOf(parent);
        // The title is the app's: a dialog with none looks like malware's.
        std::wstring title(parent ? desktop::utf8ToWide(parent->getTitle()) : L"bro");
        const bool withCancel = !buttons.no.empty();
        if (buttons.yes != "OK" || (withCancel && buttons.no != "Cancel"))
            if (const std::optional<bool> answer = taskDialog(owner, title, message, buttons)) return answer;
        UINT flags = (withCancel ? MB_OKCANCEL : MB_OK) | MB_ICONINFORMATION | MB_SETFOREGROUND;
        if (!owner) flags |= MB_TASKMODAL;
        const int r = MessageBoxW(owner, desktop::utf8ToWide(message).c_str(), title.c_str(), flags);
        if (Dialogs::blockingCancelRequested()) return false;
        if (!r) {
            LOG_WARN("[dialog] message box failed (%lu)", GetLastError());
            return std::nullopt;
        }
        return r == IDOK;
    }

    std::unique_ptr<PendingFileDialog> openFileDialog(Window* parent, const FileDialogRequest& request) override {
        setupProcess();
        return std::make_unique<PendingDialog>(ownerOf(parent), request);
    }

    bool fileDialog(Window* parent, const FileDialogRequest& request, std::vector<std::string>& picked,
                    std::string& refusal) override {
        // The script that asked is on the stack, so nothing of the page runs
        // meanwhile; the window is kept answering. A process told to stop,
        // and `bro-ctl pick --cancel`, close the dialog: a cancel.
        PendingDialog pending(ownerOf(parent), request);
        bool ok = false;
        ULONGLONG closingSince = 0;
        while (!pending.poll(ok, picked, refusal)) {
            if (util::interrupted() || Dialogs::blockingCancelRequested()) {
                if (!closingSince) {
                    LOG_INFO("dialog: closed as a cancel (%s)", util::interrupted() ? "the process is stopping"
                                                                                    : "asked by the control socket");
                    closingSince = GetTickCount64();
                }
                closeOpenDialogs();
                if (GetTickCount64() - closingSince > 2000) break;
            }
            MsgWaitForMultipleObjectsEx(0, nullptr, 8, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            pumpMessages();
        }
        if (closingSince) {
            picked.clear();
            return true;
        }
        return ok;
    }

    // Any thread. A file dialog's own wait closes it (above).
    void cancelOpen(Window*) override { closeOpenDialogs(); }
};

}  // namespace

DialogBackend& dialogs() {
    static Win32Dialogs d;
    return d;
}

}  // namespace bro::platform::win32
