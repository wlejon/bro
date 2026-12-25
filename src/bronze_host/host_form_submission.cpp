// Form submission. brokit's FormData gathers the entries; what is done with
// them is here.
//
// bro's pages are files, with no server behind them: a GET form's page reads
// its entries from location.search, and a POST form's action is loaded with
// nothing to tell it of the body. A page that wants a form's data elsewhere
// takes the submit event and fetches.

#include "bronze_host/host_form_submission.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_navigation.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_template.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_window_open.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "engine/engine.h"
#include "engine/iframe.h"
#include "util/log.h"
#include "util/object_url.h"
#include "util/remote_asset.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <system_error>

namespace bro::bronze_host {

namespace {

std::string lowered(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

// The submitter's own attribute when it has it, else the form's.
std::string attributeOf(const dom::Element* form, const dom::Element* submitter, const char* own, const char* forms) {
    return submitter && submitter->hasAttribute(own) ? submitter->getAttribute(own) : form->getAttribute(forms);
}

// `text` in application/x-www-form-urlencoded, its line ends CRLF.
void appendEncoded(std::string& out, const std::string& text) {
    static const char* const kHex = "0123456789ABCDEF";
    for (const char c : dom::withNewlines(text)) {
        const auto u = static_cast<unsigned char>(c);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '*' || c == '-' ||
            c == '.' || c == '_') {
            out += c;
        } else if (c == ' ') {
            out += '+';
        } else if (c == '\n') {
            out += "%0D%0A";
        } else {
            out += '%';
            out += kHex[u >> 4];
            out += kHex[u & 15];
        }
    }
}

// The entries as a query, a file by its name; nothing when they cannot be had,
// as when a listener of formdata submits the form it is hearing about.
std::optional<std::string> entriesOf(Value form, Value submitter) {
    const ev::Persistent formP(form), submitterP(submitter);
    const ev::GlobalValue ctor = ev::globalValue("FormData");
    if (!ctor.found || !ev::isFunction(ctor.value)) return std::nullopt;
    const Value args[2] = {formP.get(), submitterP.get()};
    const ev::CallResult made = ev::construct(ctor.value, std::span<const Value>(args, 2));
    if (made.thrown || !ev::isObject(made.value)) return std::nullopt;
    const ev::Persistent data(made.value);
    const auto query = std::make_shared<std::string>();
    const ev::Persistent each(ev::makeFunction(
        [query](Value, std::span<const Value> a) -> Value {
            const Value value = argAt(a, 0);
            const std::string name = hostDomString(argAt(a, 1));
            const std::string text = hostDomString(ev::isObject(value) ? ev::getProperty(value, "name") : value);
            if (!query->empty()) *query += '&';
            appendEncoded(*query, name);
            *query += '=';
            appendEncoded(*query, text);
            return ev::undefined();
        },
        2, "entry"));
    const Value arg = each.get();
    const ev::CallResult r =
        ev::call(ev::getProperty(data.get(), "forEach"), data.get(), std::span<const Value>(&arg, 1));
    if (r.thrown) return std::nullopt;
    return *query;
}

std::string withQuery(const std::string& url, const std::string& query) {
    const size_t hash = url.find('#');
    const std::string fragment = hash == std::string::npos ? std::string() : url.substr(hash);
    return url.substr(0, url.find_first_of("?#")) + "?" + query + fragment;
}

dom::Element* frameNamed(dom::Document* doc, const std::string& name) {
    if (!doc) return nullptr;
    for (dom::Element* frame : doc->querySelectorAll("iframe"))
        if (frame->getAttribute("name") == name) return frame;
    return nullptr;
}

std::string targetOf(const dom::Element* form, const dom::Element* submitter) {
    if (submitter && submitter->hasAttribute("formtarget")) return submitter->getAttribute("formtarget");
    if (form->hasAttribute("target")) return form->getAttribute("target");
    for (const dom::Element* base : form->document()->querySelectorAll("base"))
        if (base->hasAttribute("target")) return base->getAttribute("target");
    return {};
}

}  // namespace

void navigateTarget(dom::Document* from, const std::string& url, const std::string& target) {
    engine::Engine* eng = hostEngine();
    if (!eng || !from) return;
    const std::string keyword = lowered(target);
    if (keyword.empty() || keyword == "_self") {
        navigateFromScript(from, url, false);
        return;
    }
    if (keyword == "_parent" || keyword == "_top") {
        eng->navigateDocument(eng->iframes().isDocument(from) ? eng->document() : from, url);
        return;
    }
    dom::Element* frame = keyword == "_blank" ? nullptr : frameNamed(eng->document(), target);
    if (!frame) {
        const ev::Persistent urlV(ev::fromUtf8(url)), targetV(ev::fromUtf8(target));
        const Value args[2] = {urlV.get(), targetV.get()};
        handleWindowOpen(std::span<const Value>(args, 2));
        return;
    }
    if (util::isHttpUrl(url)) {
        // The system browser's, as from any other document.
        eng->navigateDocument(from, url);
        return;
    }
    if (util::isObjectURL(url)) {
        eng->iframes().navigate(frame, url);
        return;
    }
    const std::string path = eng->pathForAppUrl(url);
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(std::filesystem::path(std::u8string(path.begin(), path.end())), ec)) {
        LOG_WARN("navigation to '%s': not a page of the app", url.c_str());
        return;
    }
    const size_t suffix = url.find_first_of("?#");
    eng->iframes().navigate(frame, path + (suffix == std::string::npos ? std::string() : url.substr(suffix)));
}

void submitForm(dom::Element* form, dom::Element* submitter) {
    if (!form || !dom::isConnected(form)) return;
    dom::Document* doc = form->document();
    // Listeners of formdata may take either out of the document.
    const ev::Persistent formP(hostElementValue(form));
    const ev::Persistent submitterP(submitter ? hostElementValue(submitter) : ev::null());
    std::optional<std::string> query;
    {
        CompartmentScope scope(doc);
        if (!scope.entered()) return;
        query = entriesOf(formP.get(), submitterP.get());
    }
    form = hostElementOf(formP.get());
    submitter = hostElementOf(submitterP.get());
    if (!query || !form || !dom::isConnected(form)) return;

    const std::string method = lowered(attributeOf(form, submitter, "formmethod", "method"));
    if (method == "dialog") {
        for (dom::Element* p = form->parentElement(); p; p = p->parentElement()) {
            if (!dom::isHtmlTag(p, "DIALOG")) continue;
            closeDialogWith(p, submitter);
            return;
        }
        return;
    }

    const std::string action = attributeOf(form, submitter, "formaction", "action");
    // bro runs no script out of a URL.
    if (lowered(action.substr(0, 11)) == "javascript:") return;
    std::string url = action.empty() ? documentUrl(doc) : util::resolveUrl(documentBaseUrl(doc), action);
    if (method != "post") {
        url = withQuery(url, *query);
    } else if (util::isHttpUrl(url)) {
        LOG_WARN("form: a POST to '%s' is not sent; listen for submit and fetch", url.c_str());
        return;
    }
    navigateTarget(doc, url, targetOf(form, submitter));
}

}  // namespace bro::bronze_host
