// document.open, write, writeln and close (HTML §8.4).
//
// A document that has loaded is written anew: open() empties it, taking the
// listeners off it and its window, and close() parses what was written since
// in one go. The window stays the one it was, its globals and timers with it.
// The new markup's scripts run as a page's do, the classic ones in order and
// then the modules, and the load ends with them: all on a later task, for the
// script that called close() is still running.
//
// While a page's own classic scripts run, what one writes goes in after it,
// each write() a whole piece of markup.

#include "bronze_host/host_document_write.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/eval.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_trusted_types.h"
#include "bronze_host/host_values.h"
#include "cdp/cdp.h"
#include "dom/declarative_shadow.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event_dispatch.h"
#include "dom/insertion.h"
#include "dom/node_handle.h"
#include "dom/range.h"
#include "engine/app_loader.h"
#include "engine/classic_scripts.h"
#include "engine/engine.h"
#include "engine/iframe.h"
#include "util/log.h"

#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

struct Writing {
    bool open = false;
    std::string text;          // since open()
    uint64_t load = 0;         // counts the documents made here
    dom::ElementHandle script; // of the page's, that wrote last
    dom::NodeHandle<dom::Node> last;  // the end of what it wrote
};

std::shared_ptr<Writing> writingOf(dom::Document* doc) {
    auto& slot = doc->hostSlots()["document.write"];
    if (!slot) slot = std::make_shared<Writing>();
    return std::static_pointer_cast<Writing>(slot);
}

void openDocument(dom::Document* doc, Writing& w) {
    eraseDocumentListeners(doc);
    eraseDocumentHandlers(doc);
    w.open = true;
    w.text.clear();
    ++w.load;
    hostReplaceChildren(doc->documentNode(), doc->createElement("html"));
    if (isParsedDocument(doc)) return;
    doc->setReadyState("loading");
    cdp::documentOpened(compartmentForDocument(doc)->id);
}

// The scripts of a document written, and the end of its load, as
// runHostSubDocScripts has a frame's.
void finishLoad(engine::Engine& engine, Compartment& c, dom::Document* doc,
                const std::vector<engine::ScriptEntry>& scripts, const std::string& basePath) {
    const auto run = [&](const std::string& code, const std::string& name, bool moduleFile, ScriptGoal goal) {
        return c.id == 0 ? evalAppScript(engine, code, name, moduleFile, goal)
                         : evalSubDocScript(engine, c, code, name, moduleFile, goal);
    };
    const std::string page = basePath + "/<inline>";
    const engine::ClassicScripts classic(scripts, page);
    if (!classic.empty()) {
        engine::HostRuntimeBridge& bridge = engine.hostBridge();
        classic.run(bridge, classic.unit(bridge), page, [&](const std::string& code, const std::string& name) {
            return run(code, name, false, ScriptGoal::ClassicScripts);
        });
    }
    if (dom::Document::isLiveDocument(doc)) dom::advanceDocumentReadiness(doc, "interactive");
    for (const engine::ScriptEntry& s : scripts) {
        if (!s.isModule) continue;
        const std::string code = s.isInline() ? s.code : engine::AppLoader::loadFile(s.path);
        if (!code.empty()) run(code, s.isInline() ? page : s.path, !s.isInline(), ScriptGoal::Module);
    }
    if (!dom::Document::isLiveDocument(doc)) return;
    dom::completeDocumentLoad(doc, [&] {
        if (ev::runningCompartment()) engine.iframes().markStructureChanged();
        else if (c.id == 0) engine.iframes().sync();
        else if (engine.iframes().isDocument(doc)) engine.iframes().syncDocument(doc);
    });
}

void closeDocument(dom::Document* doc, const std::shared_ptr<Writing>& w) {
    if (!w->open) return;
    w->open = false;
    const std::string html = std::exchange(w->text, {});
    dom::Document* made = parseIntoNewDocument(html);
    const dom::DocumentType* type = made->doctype();
    dom::DocumentType* doctype =
        type ? doc->createDocumentType(type->name(), type->publicId(), type->systemId()) : nullptr;
    if (dom::Element* root = made->documentElement()) hostReplaceChildren(doc->documentNode(), root);
    if (doctype) doc->setDoctype(doctype);
    dom::attachDeclarativeShadowRoots(doc);

    engine::Engine* engine = hostEngine();
    if (!engine || isParsedDocument(doc)) return;
    engine::AppManifest manifest = engine::AppLoader::pageManifest(html, doc->basePath(), false, &engine->assetMounts());
    doc->setBasePath(manifest.basePath);
    if (!manifest.importMap.empty()) doc->setImportMap(manifest.importMap);
    doc->syncSheets();  // its links are asked for, on tasks before this one
    const uint64_t load = w->load;
    postHostTask([engine, doc, load, weak = std::weak_ptr<Writing>(w), manifest = std::move(manifest)] {
        // Gone with its document, or written again since.
        const auto still = weak.lock();
        if (!still || still->load != load || !dom::Document::isLiveDocument(doc)) return;
        Compartment* c = compartmentForDocument(doc);
        runEntry(c, EntryKind::Async, [engine, c, doc, scripts = manifest.scripts, base = manifest.basePath] {
            if (dom::Document::isLiveDocument(doc)) finishLoad(*engine, *c, doc, scripts, base);
        });
    });
    engine->requestPresent();
}

// The page's classic script running now, in the tree.
dom::Element* runningScript(dom::Document* doc) {
    const ev::Persistent object(hostDocumentValue(doc));
    if (!ev::isObject(object.get())) return nullptr;
    dom::Element* el = hostElementOf(ev::getProperty(object.get(), "currentScript"));
    return el && dom::treeParent(el) ? el : nullptr;
}

void insertAfterScript(dom::Document* doc, Writing& w, const std::string& html) {
    dom::Element* script = runningScript(doc);
    if (!script) {
        LOG_WARN("document.write: ignored, as in a module or a deferred script while its page loads");
        return;
    }
    if (w.script.get() != script) {
        w.script.assign(doc, script);
        w.last.assign(doc, script);
    }
    dom::Node* after = w.last.get();
    if (!after || !dom::treeParent(after)) after = script;
    dom::Range range;
    range.setDocument(doc);
    dom::Node* piece = range.createContextualFragment(html);
    range.setDocument(nullptr);
    if (!piece || piece->childNodes().empty()) return;
    w.last.assign(doc, piece->childNodes().back());
    hostInsertNode(dom::treeParent(after), piece, dom::siblingAfter(after));
}

void write(dom::Document* doc, const std::string& html) {
    const std::shared_ptr<Writing> w = writingOf(doc);
    if (!w->open && !isParsedDocument(doc) && doc->readyState() != "complete") return insertAfterScript(doc, *w, html);
    if (!w->open) openDocument(doc, *w);
    w->text += html;
}

// The document a member acts on; throws for one that cannot be written.
dom::Document* writable(dom::Document* fixed, const char* member) {
    dom::Document* doc = documentFor(fixed);
    const std::string who = std::string("Failed to execute '") + member + "' on 'Document': ";
    if (!doc) ev::throwError(who + "the document is gone.");
    if (doc->isXml()) {
        ev::throwValue(hostMakeDomError("InvalidStateError", who + "Only HTML documents support " + member + "()."));
    }
    return doc;
}

std::string written(std::span<const Value> a, const char* sink) {
    // Rooted: a string's conversion may run a page's policy.
    std::vector<ev::Persistent> held;
    for (const Value& v : a) held.emplace_back(v);
    std::string text;
    for (const ev::Persistent& v : held) text += trustedSinkText(v.get(), TrustedKind::Html, sink);
    return text;
}

}  // namespace

void rewriteDocument(dom::Document* doc, const std::string& html) {
    const std::shared_ptr<Writing> w = writingOf(doc);
    openDocument(doc, *w);
    w->text = html;
    closeDocument(doc, w);
}

void decorateDocumentWrite(ObjectBuilder& b, dom::Document* fixed) {
    b.def("open", 0, [fixed](Value self, std::span<const Value>) -> Value {
        const ev::Persistent object(self);
        dom::Document* doc = writable(fixed, "open");
        // A page still loading goes on: what is written goes in where it is.
        const std::shared_ptr<Writing> w = writingOf(doc);
        if (isParsedDocument(doc) || w->open || doc->readyState() == "complete") openDocument(doc, *w);
        return object.get();
    });
    b.def("write", 0, [fixed](Value, std::span<const Value> a) -> Value {
        const std::string html = written(a, "Document write");
        write(writable(fixed, "write"), html);
        return ev::undefined();
    });
    b.def("writeln", 0, [fixed](Value, std::span<const Value> a) -> Value {
        const std::string html = written(a, "Document writeln") + "\n";
        write(writable(fixed, "writeln"), html);
        return ev::undefined();
    });
    b.def("close", 0, [fixed](Value, std::span<const Value>) -> Value {
        dom::Document* doc = writable(fixed, "close");
        closeDocument(doc, writingOf(doc));
        return ev::undefined();
    });
}

}  // namespace bro::bronze_host
