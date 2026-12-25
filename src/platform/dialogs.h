#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bro::platform {

class Window;
struct PrintJob;

/// The native half of a dialog, which the active WindowSystem provides.
/// Dialogs (below) owns the policy — who answers, filter validation — and
/// calls this only when a user is there to ask.
class DialogBackend {
public:
    virtual ~DialogBackend() = default;

    /// The words on a message box's buttons; no `no` is a box with one button.
    struct Buttons {
        std::string yes = "OK";
        std::string no;
    };
    /// A message box over `parent` (may be null). Answers whether `yes` was
    /// chosen (closing a box that has a `no` is `no`); nullopt when no message
    /// box could be shown at all.
    virtual std::optional<bool> messageBox(Window* parent, const std::string& message,
                                           const Buttons& buttons) = 0;

    struct FileFilter {
        std::string name;
        std::string pattern;  // `png;jpg` or `*`, already validated
    };
    enum class FileDialogKind { OpenFile, OpenFolder, SaveFile };
    struct FileDialogRequest {
        FileDialogKind kind = FileDialogKind::OpenFile;
        std::vector<FileFilter> filters;  // OpenFile / SaveFile
        std::string defaultLocation;      // folder, or the save name; "" = none
        bool allowMultiple = false;       // OpenFile / OpenFolder
    };

    /// A file dialog that stays open while the app runs on.
    class PendingFileDialog {
    public:
        virtual ~PendingFileDialog() = default;
        /// Non-blocking, on the main thread: true once the dialog is
        /// answered, then `ok` with the chosen paths (none for a cancel), or
        /// !ok for a refusal with the reason in `refusal`.
        virtual bool poll(bool& ok, std::vector<std::string>& picked, std::string& refusal) = 0;
    };
    /// Open a file dialog and return at once; the answer comes through poll().
    virtual std::unique_ptr<PendingFileDialog> openFileDialog(Window* parent,
                                                              const FileDialogRequest& request) = 0;

    /// Show a file dialog and block until it is answered. True with the
    /// chosen paths (none for a cancel); false when the dialog was refused,
    /// with the reason in `refusal`.
    virtual bool fileDialog(Window* parent, const FileDialogRequest& request,
                            std::vector<std::string>& picked, std::string& refusal) = 0;

    /// Close the native dialog now up over `parent`, as its Cancel would, from
    /// any thread (Dialogs::cancelBlocking). A backend that cannot leaves it
    /// up; the blocking wait still answers with a cancel.
    virtual void cancelOpen(Window* parent) { (void)parent; }
};

/// Native dialogs as engine operations, with no scripting runtime in sight.
/// The bronze host layer's `alert`/`confirm`/`prompt`/`show*Dialog` globals and
/// the C-ABI dialogs bridge are thin wrappers over these, so a compiled app's
/// `confirm()` obeys the same headless auto-answer a scripted one does.
///
/// Only a windowed run has someone to answer a dialog. Headless and server
/// runs set `setInteractive(false)`: the modal dialogs answer themselves
/// (`setAutoDialogAnswer`), and the file dialogs return what `setPickedFiles`
/// queued, once. A dialog that blocks a window nobody is looking at is a hang.
class Dialogs {
public:
    /// The window dialogs are parented on (null for none).
    static void setWindow(Window* window);
    static void setInteractive(bool interactive);

    /// Queue what the next file/folder/save dialog (or `<input type=file>`
    /// pick) returns when there is no user to ask. Headless exposes this as
    /// `setPickedFiles()`.
    static void setPickedFiles(std::vector<std::string> paths);
    /// Answer the next file, folder or save dialog — a window's too — with
    /// `paths` instead of opening it (none is a cancel), once. `bro-ctl pick`:
    /// an agent driving a window cannot operate the system's own dialog.
    static void answerNextFileDialog(std::vector<std::string> paths);
    static bool hasAgentAnswer();
    /// What a blocking dialog of this window has the main thread parked in —
    /// "file", "folder", "save" or "message" — or null when none is up. Any
    /// thread: the control socket answers with it rather than queueing work
    /// for a main thread that will not take it until the dialog is closed.
    static const char* blockedOn();
    /// Cancel the blocking dialog the main thread is parked in, from any
    /// thread — `bro-ctl pick --cancel` sent while one is up. The page's call
    /// answers with a cancel (no paths; a message box as Cancel). On macOS and
    /// Linux the dialog itself is closed; elsewhere a file dialog stops being
    /// waited on (the system's window may stay up until it is closed, its
    /// late answer dropped) and a message box holds until it is closed. False
    /// when no blocking dialog is up.
    static bool cancelBlocking();
    /// Whether `cancelBlocking` was asked for the dialog now up: the backend's
    /// wait loop answers with a cancel when it was.
    static bool blockingCancelRequested();
    /// What alert/confirm/prompt do when there is no user: `accept` decides
    /// confirm's answer and whether prompt returns its default (true) or
    /// nullopt (false). Defaults to accepting, so a script driving an app walks
    /// through its confirmation prompts rather than stopping at the first one.
    /// Headless exposes this as `setDialogAnswer()`.
    static void setAutoDialogAnswer(bool accept);

    /// Asked before alert, confirm and prompt are shown or answered: a DevTools
    /// client's answer (src/cdp), or nullopt when there is none and they go on
    /// as above. `type` is "alert", "confirm" or "prompt".
    struct ScriptAnswer {
        bool accepted = false;
        std::string text;  // prompt's
    };
    using ScriptDialogHook = std::function<std::optional<ScriptAnswer>(const char* type, const std::string& message,
                                                                       const std::string& defaultText)>;
    static void setScriptDialogHook(ScriptDialogHook hook);

    /// Called on the main thread with the paths every file, folder and save
    /// dialog (sync, async, `<input type=file>`) answered with, before the
    /// caller sees them: the engine grants them to the app (the powerbox,
    /// engine/app_permissions.h).
    using PickHook = std::function<void(const std::vector<std::string>& paths)>;
    static void setPickHook(PickHook hook);

    /// Ask the user whether the app may have a capability: Allow / Don't allow.
    /// nullopt when there is no answer: no message box could be shown, the
    /// process was told to stop or cancelBlocking() closed it, or a headless
    /// run whose script never chose one with setDialogAnswer() (an unanswered
    /// prompt is a deny the caller does not keep).
    static std::optional<bool> askPermission(const std::string& message);

    static void showAlert(const std::string& message);
    static bool showConfirm(const std::string& message);
    /// Answers the default text, or nullopt for a cancel — prompt's two
    /// outcomes; there is no text entry in a message box.
    static std::optional<std::string> showPrompt(const std::string& message,
                                                 const std::string& defaultText = "");

    /// The three file dialogs. `filter` is name and pattern alternating
    /// (`"Images|png;jpg|All files|*"`; a lone pattern is a filter called
    /// "Files"), and a pattern is `[a-zA-Z0-9_.-]` extensions separated by `;`
    /// or a bare `*`. Anything else is refused BEFORE a dialog opens: the call
    /// returns false with `refusal` set, which a caller must not report as a
    /// cancel — a cancel is `true` with nothing picked. A refusal reaches the
    /// script as an exception carrying the refusal's sentence, because the
    /// script wrote the filter being objected to.
    static bool showOpenFileDialog(const std::string& filter, bool allowMultiple,
                                   std::vector<std::string>& picked, std::string& refusal);
    static bool showOpenFolderDialog(const std::string& defaultLocation, bool allowMultiple,
                                     std::vector<std::string>& picked, std::string& refusal);
    /// `saved` is nullopt for a cancel.
    static bool showSaveFileDialog(const std::string& filter, const std::string& defaultName,
                                   std::optional<std::string>& saved, std::string& refusal);

    /// The same three dialogs without blocking: the app keeps running its
    /// frames (animation, audio fed from script, timers) while the dialog is
    /// up, and `done` is called on the main thread from pumpAsync() once it
    /// is answered: (true, paths) — none for a cancel, a save's one path —
    /// or (false, {}, refusal). Headless answers as the blocking ones do, at
    /// the next pump, so a caller never sees its answer inside the call.
    using FileDialogDone = std::function<void(bool ok, std::vector<std::string> picked, std::string refusal)>;
    static void openFileDialogAsync(const std::string& filter, bool allowMultiple, FileDialogDone done);
    static void openFolderDialogAsync(const std::string& defaultLocation, bool allowMultiple, FileDialogDone done);
    static void saveFileDialogAsync(const std::string& filter, const std::string& defaultName, FileDialogDone done);
    /// The system's print dialog for `job` (platform/printing.h), without
    /// blocking. False, and nothing opened, when there is no user to ask, an
    /// agent's answer waits for the next file dialog, or the system has none:
    /// the caller asks where to save instead.
    static bool openPrintDialog(PrintJob job);
    /// Settle the async dialogs answered since the last call; once a frame.
    static void pumpAsync();

    /// `<input type=file>`'s picker: `accept` is the attribute's comma list of
    /// `.ext` / `image/*` tokens, turned into one filter. Empty on cancel or
    /// refusal (the attribute is the page's, not a script's, so there is no
    /// one to throw at).
    static std::vector<std::string> pickFiles(const std::string& accept,
                                              bool allowMultiple);

    /// The filter string the last open/save file dialog was asked for
    /// ("Accepted files|wav;mp3;..."), shown or not: what headless's
    /// lastFileDialogFilter() reports.
    static std::string lastFileFilter();
};

} // namespace bro::platform
