// Script elements a page inserts (HTML §4.12.1.1, "prepare the script
// element" when a script becomes connected): an inline classic script runs at
// once, inside the appendChild / insertBefore / append that connected it, as
// jQuery's globalEval and every inline loader expect; one with a src is
// fetched and run on a later task, then fires `load`, or `error` when the
// fetch failed (missing, unreachable, refused by the app's permissions).
//
// A script runs once: dom::Element::scriptStarted is HTML's "already started",
// set by the parser for the page's own scripts and for those innerHTML makes
// (which never run), and cleared by createContextualFragment, whose scripts
// do. A module script runs on a later task, inline or not. Data blocks are left
// alone.

#include "bronze_host/host_inserted_scripts.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/eval_jit.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_selected_content.h"
#include "bronze_host/host_url_reflect.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/node_handle.h"
#include "dom/selected_content.h"
#include "engine/app_loader.h"
#include "engine/engine.h"
#include "engine/iframe.h"
#include "util/log.h"
#include "util/object_url.h"
#include "util/remote_asset.h"
#include "util/string_utils.h"
#include "util/subresource_access.h"

#include <cctype>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

std::string trimmedLowerType(const dom::Element* el) {
    std::string type = el->getAttribute("type");
    if (type.empty() && el->hasAttribute("language")) type = "text/" + el->getAttribute("language");
    for (char& c : type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const size_t b = type.find_first_not_of(" \t\r\n");
    return b == std::string::npos ? std::string() : type.substr(b, type.find_last_not_of(" \t\r\n") - b + 1);
}

void fireScriptEvent(dom::Element* el, const char* type) {
    dom::Event evt(type, false, false);
    evt.setIsTrusted(true);
    if (auto* eng = hostEngine()) eng->dispatchElementEvent(el, evt);
}

// `file`: the text of a script's file, whose functions are kept; text written
// into the page can be new each time, and is freed once nothing reaches it.
void runScriptText(const std::string& code, const std::string& name, bool file) {
    auto* eng = hostEngine();
    if (!eng) return;
    ev::CallResult r = evalScriptJitResult(*eng, code, name, nullptr, false, ScriptGoal::ClassicScript,
                                            /*allowAot=*/true, /*keepFunctions=*/file);
    if (r.thrown) {
        ev::Persistent thrown(r.value);
        if (!hostDispatchUncaughtError(thrown.get())) reportBronzeError(name.c_str(), thrown.get());
    }
}

// The file a script's src names: a bro://app/ URL's file, an http(s) URL as
// is (AppLoader fetches it through the app's `net`), else none.
std::string scriptSourcePath(const std::string& url) {
    if (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0) return url;
    auto* eng = hostEngine();
    return eng ? eng->pathForAppUrl(url) : std::string();
}

void runModuleText(const std::string& code, const std::string& name, bool file) {
    auto* eng = hostEngine();
    if (!eng) return;
    Compartment& c = *currentCompartment();
    if (c.id == 0) evalAppScript(*eng, code, name, file, ScriptGoal::Module);
    else evalSubDocScript(*eng, c, code, name, file, ScriptGoal::Module);
}

// A document runs the module at a URL once, however many of its scripts name it.
bool firstOfModule(dom::Document* doc, const std::string& url) {
    using Ran = std::set<std::string>;
    auto& slot = doc->hostSlots()["insertedModules"];
    if (!slot) slot = std::make_shared<Ran>();
    return std::static_pointer_cast<Ran>(slot)->insert(url).second;
}

// `body` on a later task, if the element is still there: an entry of the
// element's document, so what it reads is asked of that document's grants (an
// appview's, not the page's) and what it runs runs in that realm.
void postDocumentTask(const dom::ElementHandle& handle, std::function<void(dom::Element*)> body) {
    postHostTask([handle, body = std::move(body)] {
        const dom::Element* el = handle.get();
        if (!el) return;
        runEntry(el->document(), EntryKind::Async, [handle, body] {
            if (dom::Element* target = handle.get()) body(target);
        });
    });
}

void prepareScript(dom::Element* el) {
    if (el->scriptStarted() || el->ns() != dom::Element::Namespace::HTML) return;
    const std::string type = trimmedLowerType(el);
    const bool module = type == "module";
    if (!module && !engine::AppLoader::isClassicScriptType(type)) return;
    const bool external = el->hasAttribute("src");
    std::string text;
    if (!external) {
        text = el->textContent();
        if (text.empty()) return;  // not started: text inserted later runs it
    }
    el->setScriptStarted(true);
    dom::Document* doc = el->document();
    const dom::ElementHandle handle(doc, el);
    if (!external) {
        if (!module) {
            // In its document's realm, whichever page's script inserted it.
            runEntry(doc, EntryKind::Sync, [text, url = documentUrl(doc)] { runScriptText(text, url, /*file=*/false); });
            return;
        }
        postDocumentTask(handle, [text](dom::Element* target) {
            runModuleText(text, target->document()->basePath() + "/<inline>", /*file=*/false);
        });
        return;
    }
    const std::string url = reflectedUrl(el, "src");
    // A blob: URL may be revoked as soon as this returns, so its bytes are
    // taken now; the script still runs on the later task.
    std::optional<std::string> held;
    if (util::isInlineURL(url)) held = engine::AppLoader::readFile(url);
    postDocumentTask(handle, [handle, url, module, held = std::move(held)](dom::Element* target) {
        const std::string path = held ? std::string() : scriptSourcePath(url);
        const std::optional<std::string> body =
            held ? held : path.empty() ? std::nullopt : engine::AppLoader::readFile(path);
        if (!body) {
            fireScriptEvent(target, "error");
            return;
        }
        if (!module) runScriptText(*body, url, /*file=*/!held);
        else if (firstOfModule(target->document(), url)) runModuleText(*body, held ? url : path, /*file=*/!held);
        if (dom::Element* again = handle.get()) fireScriptEvent(again, "load");
    });
}

// Document::SheetLoader: called from a style resolve, so nothing here runs
// script or touches the sheets. A <style> has its sheet already and is owed
// its `load`. The sheet is found as a page's own links are
// (Engine::Impl::initAppRealm), from the document's base folder.
void loadLinkedSheet(dom::Element* link) {
    dom::Document* doc = link->document();
    auto* eng = hostEngine();
    if (!doc || !eng) return;
    if (link->tagName() == "STYLE") {
        postDocumentTask(dom::ElementHandle(doc, link), [](dom::Element* el) { fireScriptEvent(el, "load"); });
        return;
    }
    const std::string href = link->getAttribute("href");
    const std::string url = util::trim(href);
    std::optional<std::string> held;
    // (A data: URL that says it is something other than CSS is no sheet.)
    const bool notCss = util::toLower(url.substr(0, 5)) == "data:" && util::toLower(url.substr(5, 8)) != "text/css";
    if (util::isInlineURL(url) && !notCss) held = engine::AppLoader::readFile(url);
    dom::ElementHandle handle(doc, link);
    postDocumentTask(handle, [href, url, held = std::move(held)](dom::Element* el) {
        auto* engine = hostEngine();
        dom::Document* d = el->document();
        // Out of the tree, or asked for another since.
        if (!d || !engine || d->linkHref(el) != href) return;
        const bool remote = util::isHttpUrl(url);
        const std::string path = engine::AppLoader::resolvePath(
            d->basePath(), remote || util::isInlineURL(url) ? url : url.substr(0, url.find_first_of("?#")),
            &engine->assetMounts());
        std::optional<std::string> css = held;
        if (!css && !util::isInlineURL(url)) {
            const std::string refused = util::subresourceRefusal(path);
            if (refused.empty()) css = engine::AppLoader::readFile(path);
            else LOG_WARN("<link rel=stylesheet>: %s", refused.c_str());
        }
        if (css) {
            const dom::Document::AuthorSheet sheet{std::move(*css), engine::AppLoader::folderOf(path), path};
            d->setLinkedSheet(el, &sheet);
        } else {
            d->setLinkedSheet(el, nullptr);
        }
        fireScriptEvent(el, css ? "load" : "error");
    });
    eng->requestPresent();
}

}  // namespace

void installSheetLoader() { dom::Document::setSheetLoader(&loadLinkedSheet); }

void runInsertedScripts(dom::Element* root) {
    if (!root || !dom::isConnected(root)) return;
    std::vector<dom::ElementHandle> steps;
    dom::Document* doc = root->document();
    // An option or a <selectedcontent> brings its select's copies up to date.
    const bool copies = dom::selectedContentInUse();
    auto isCopyPart = [copies](const dom::Element* el) {
        return copies && (dom::isHtmlTag(el, "OPTION") || dom::isHtmlTag(el, "SELECTEDCONTENT"));
    };
    // Frames load later (Iframes::sync), and a blob: one is held for it now.
    auto* eng = hostEngine();
    auto visit = [&](dom::Element* el) {
        if (el->isFrameHost()) {
            if (eng) eng->iframes().holdSource(el);
        } else if (isCopyPart(el) || !el->scriptStarted()) {
            steps.emplace_back(doc, el);
        }
    };
    if (root->tagName() == "script" || root->tagName() == "SCRIPT" || root->isFrameHost()) {
        visit(root);
    } else {
        if (isCopyPart(root)) visit(root);
        if (!root->childNodes().empty()) {
            for (dom::Element* el : root->querySelectorAll(copies ? "script, iframe, embed, object, option, selectedcontent"
                                                                  : "script, iframe, embed, object")) {
                if (el->isFrameHost() || isCopyPart(el) || el->tagName() == "script" || el->tagName() == "SCRIPT")
                    visit(el);
            }
        }
    }
    // Each in tree order; one may remove or insert the others.
    for (auto& h : steps) {
        dom::Element* el = h.get();
        if (!el || !dom::isConnected(el)) continue;
        if (isCopyPart(el)) selectedContentConnected(el);
        else prepareScript(el);
    }
}

}  // namespace bro::bronze_host
