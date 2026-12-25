// Page's dialogs. While a client has Page enabled, alert(), confirm() and
// prompt() are its to answer, windowed and headless alike: the page waits in
// the call until Page.handleJavaScriptDialog, as Chrome's does, and with no
// client they are what they always are. A file input's picker is a client's
// too once it asked for that: it is told of the input, and gives it files with
// DOM.setFileInputFiles.

#include "cdp/cdp_host.h"

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_element.h"
#include "dom/element.h"
#include "embed/embed.h"
#include "engine/element_activation.h"
#include "platform/dialogs.h"

#include <optional>

namespace bro::cdp {

namespace {

namespace ev = bronze::embed;
namespace bh = bro::bronze_host;
using platform::Dialogs;

bool g_open = false;
std::optional<Dialogs::ScriptAnswer> g_answer;

std::optional<Dialogs::ScriptAnswer> onScriptDialog(const char* type, const std::string& message,
                                                    const std::string& defaultText) {
    if (!bh::onPageRealmThread()) return std::nullopt;
    Host& h = Host::get();
    if (g_open || !h.serving() || !h.hasEngine()) return std::nullopt;
    const std::string page = h.targetOf(bh::currentCompartmentId());
    if (!h.enabledAt(page, "Page")) return std::nullopt;
    const Frame* f = h.frameOf(bh::currentCompartmentId());
    if (!f) f = h.frameById(page);
    const std::string frame = f ? f->id : page, url = f ? f->url : std::string("bro://app/");
    g_open = true;
    g_answer.reset();
    h.eventAt(page, "Page.javascriptDialogOpening", object([&](JsonOut& j) {
        j.key("url").string(url).key("frameId").string(frame).key("message").string(message).key("type").string(type);
        j.key("hasBrowserHandler").boolean(false).key("defaultPrompt").string(defaultText);
    }));
    h.runPaused(page, "Page", [] { return g_answer.has_value(); }, [](const std::string& method) {
        return method == "Page.handleJavaScriptDialog" || method == "Page.enable" ||
               method.rfind("Browser.", 0) == 0 || method.rfind("Target.", 0) == 0;
    });
    g_open = false;
    // The clients went away: as a person closes it.
    const Dialogs::ScriptAnswer answer = g_answer.value_or(Dialogs::ScriptAnswer{});
    h.eventAt(page, "Page.javascriptDialogClosed", object([&](JsonOut& j) {
        j.key("frameId").string(frame).key("result").boolean(answer.accepted).key("userInput").string(answer.text);
    }));
    return answer;
}

bool onFilePicker(dom::Element* el) {
    Host& h = Host::get();
    if (!h.serving() || !h.hasEngine()) return false;
    const bh::Compartment* c = bh::compartmentForDocument(el->document());
    const Frame* f = c ? h.frameOf(c->id) : nullptr;
    if (!f) return false;
    const std::string page = f->target;
    bool wanted = false;
    h.eachSessionAt(page, {}, [&](Session& s) { wanted = wanted || s.interceptFiles; });
    if (!wanted) return false;
    bh::CompartmentScope scope(el->document());
    ev::Persistent id;
    if (!scope.entered() || !h.callAgent(c->id, "nodeIdOf", {ev::Persistent(bh::hostElementValue(el))}, &id)) return false;
    const std::string params = object([&](JsonOut& j) {
        j.key("frameId").string(f->id).key("backendNodeId").raw(number(ev::toDouble(id.get())));
        j.key("mode").string(el->hasAttribute("multiple") ? "selectMultiple" : "selectSingle");
    });
    h.eachSessionAt(page, {}, [&](Session& s) {
        if (s.interceptFiles) h.eventTo(s, "Page.fileChooserOpened", params);
    });
    return true;
}

}  // namespace

void registerDialogMethods(Host& h) {
    Dialogs::setScriptDialogHook(onScriptDialog);
    engine::setFilePickerHook(onFilePicker);
    h.on("Page.handleJavaScriptDialog", [](Host& h, const CallPtr& c) {
        if (!g_open || g_answer) return h.fail(c, kServerError, "No dialog is showing");
        Dialogs::ScriptAnswer answer;
        answer.accepted = c->flag("accept");
        if (answer.accepted) answer.text = c->str("promptText");
        g_answer = answer;
        h.reply(c);
    });
    h.on("Page.setInterceptFileChooserDialog", [](Host& h, const CallPtr& c) {
        h.sessionOf(c)->interceptFiles = c->flag("enabled");
        h.reply(c);
    });
}

}  // namespace bro::cdp
