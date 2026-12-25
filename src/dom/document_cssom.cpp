// The document's sheets as the CSSOM sees them: which element each sheet is
// (a <style>, a <link rel=stylesheet>), their tree order, a CSSOM edit's
// text, the disabled flag, and the constructed sheets a document or shadow
// root adopts. The CSSOM objects themselves are JavaScript (bronze_host's
// js/cssom_sheets.js); this is what they read and write.
//
// The cascade is rebuilt from retainedSheets_ whenever a sheet is removed,
// edited, disabled, reordered or adopted; a <style> appended after every
// other document sheet (the CSS-in-JS case) is still added incrementally.

#include "dom/document.h"
#include "dom/document_internal.h"
#include "dom/element.h"
#include "dom/shadow_root.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bro::dom {

bool isStylesheetLink(const Element* el) {
    if (el->hasAttribute("disabled")) return false;
    // A type that is not CSS's says the link is no use here.
    std::string type = el->getAttribute("type");
    for (auto& c : type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (type.find_first_not_of(" \t\r\n\f") != std::string::npos && type.find("text/css") == std::string::npos) return false;
    // rel is a space-separated token list; "stylesheet" among them, and not
    // an alternate stylesheet (which does not apply).
    std::string rel = el->getAttribute("rel");
    for (auto& c : rel) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    bool sheet = false, alternate = false;
    size_t i = 0;
    while (i < rel.size()) {
        while (i < rel.size() && std::isspace(static_cast<unsigned char>(rel[i]))) ++i;
        size_t j = i;
        while (j < rel.size() && !std::isspace(static_cast<unsigned char>(rel[j]))) ++j;
        const std::string tok = rel.substr(i, j - i);
        if (tok == "stylesheet") sheet = true;
        if (tok == "alternate") alternate = true;
        i = j;
    }
    return sheet && !alternate;
}

bool isCssStyleElement(const Element* el) {
    if (el->tagName() != "STYLE") return false;
    std::string type = el->getAttribute("type");
    for (auto& c : type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return type.empty() || type == "text/css";
}

Document::SheetLoader Document::s_sheetLoader = nullptr;

bool Document::sheetApplies(const RetainedSheet& rs) const {
    if (rs.disabled) return false;
    if (!rs.owner || rs.adopted || !hasMediaContext_) return true;
    const std::string media = rs.mediaSet ? rs.media : std::string(rs.owner->getAttribute("media"));
    return media.find_first_not_of(" \t\r\n\f") == std::string::npos ||
           htmlayout::css::evaluateMediaQuery(media, mediaContext_);
}

std::string Document::linkHref(const Element* link) const {
    auto it = linkHrefs_.find(link);
    return it == linkHrefs_.end() ? std::string() : it->second;
}

bool Document::loadLinks(const std::vector<Element*>& all) {
    // One that left the tree asks again when it is back.
    std::unordered_map<const Element*, std::string> kept;
    std::vector<Element*> ask;
    bool lost = false;
    for (Element* e : all) {
        if (e->tagName() != "LINK") continue;
        const std::string href = isStylesheetLink(e) ? e->getAttribute("href") : std::string();
        const std::string asked = linkHref(e);
        if (!href.empty()) kept.emplace(e, href);
        if (href == asked) continue;
        if (!href.empty()) {
            ask.push_back(e);   // the sheet it has stays until the new one is read
            continue;
        }
        const size_t before = retainedSheets_.size();
        retainedSheets_.erase(std::remove_if(retainedSheets_.begin(), retainedSheets_.end(),
                                             [e](const RetainedSheet& rs) { return rs.owner == e && !rs.scope; }),
                              retainedSheets_.end());
        lost = lost || retainedSheets_.size() != before;
    }
    linkHrefs_ = std::move(kept);
    if (s_sheetLoader)
        for (Element* e : ask) s_sheetLoader(e);
    return lost;
}

void Document::setLinkedSheet(Element* link, const AuthorSheet* sheet) {
    auto it = std::find_if(retainedSheets_.begin(), retainedSheets_.end(),
                           [link](const RetainedSheet& rs) { return rs.owner == link && !rs.scope; });
    if (!sheet) {
        if (it == retainedSheets_.end()) return;
        retainedSheets_.erase(it);
        rebuildCascade();
        return;
    }
    RetainedSheet fresh{htmlayout::css::parse(sheet->css), nullptr, htmlayout::css::Origin::Author, false};
    fresh.sheet.baseUrl = sheet->baseUrl;
    fresh.sheet.file = sheet->file;
    fresh.owner = link;
    fresh.source = sheet->css;
    if (it != retainedSheets_.end()) *it = std::move(fresh);
    else retainedSheets_.push_back(std::move(fresh));
    std::vector<Element*> all;
    if (root_) collectElements(root_, all);
    orderSheets(all);
    rebuildCascade();
}

void Document::rebuildCascade() {
    cascade_.clear();
    for (auto& rs : retainedSheets_)
        if (sheetApplies(rs))
            cascade_.addStylesheet(rs.sheet, rs.scope, hasMediaContext_ ? &mediaContext_ : nullptr, rs.origin);
    mediaRebuilt_ = true;
    markDirty();
}

bool Document::registerCustomProperty(const htmlayout::css::PropertyRule& rule) {
    if (!cascade_.registerProperty(rule)) return false;
    rebuildCascade();
    return true;
}

void Document::orderSheets(const std::vector<Element*>& order) {
    std::unordered_map<const Element*, size_t> pos;
    for (size_t i = 0; i < order.size(); ++i) pos.emplace(order[i], i);
    // Ranks: the UA sheet, then the document's sheets (a linked sheet with no
    // element first, then the element-owned ones by tree position), then the
    // document's adopted sheets, then shadow-scoped ones as they came.
    auto rank = [&](const RetainedSheet& rs) -> std::pair<int, size_t> {
        if (rs.origin != htmlayout::css::Origin::Author) return {0, 0};
        if (rs.scope) return {4, 0};
        if (rs.adopted) return {3, 0};
        if (!rs.owner) return {1, 0};
        auto it = pos.find(rs.owner);
        return {2, it == pos.end() ? order.size() : it->second};
    };
    std::stable_sort(retainedSheets_.begin(), retainedSheets_.end(),
                     [&](const RetainedSheet& a, const RetainedSheet& b) { return rank(a) < rank(b); });
}

// A <style> inserted at runtime (createElement("style") + head.appendChild, the
// CSS-in-JS pattern) never went through parse(), so its rules aren't in the
// cascade; one removed takes its rules with it; one whose text changed is
// parsed again (a CSSOM edit owns its rules until its children change). Runs from
// resolveStyles when the tree's structure changed. Returns whether the rules
// changed.
bool Document::reconcileStyleElements() {
    styleElsDirty_ = false;
    if (!documentElement_) return false;
    std::vector<Element*> all;
    collectElements(root_, all);
    std::unordered_set<const Element*> connected;
    for (auto* e : all) {
        if (isCssStyleElement(e) || e->tagName() == "LINK") connected.insert(e);
    }

    bool changed = sheetsStale_;
    sheetsStale_ = false;
    // Document-scope sheets whose element left the document go with it.
    const size_t before = retainedSheets_.size();
    retainedSheets_.erase(std::remove_if(retainedSheets_.begin(), retainedSheets_.end(),
                                         [&](const RetainedSheet& rs) {
                                             return rs.owner && !rs.scope && !connected.count(rs.owner);
                                         }),
                          retainedSheets_.end());
    if (retainedSheets_.size() != before) changed = true;
    if (loadLinks(all)) changed = true;

    std::unordered_map<const Element*, size_t> byOwner;
    for (size_t idx = 0; idx < retainedSheets_.size(); ++idx) {
        const auto& rs = retainedSheets_[idx];
        if (rs.owner && !rs.scope) byOwner.emplace(rs.owner, idx);
    }
    bool appendedOnly = true;   // every new sheet comes after every existing one
    bool hasAdopted = false;
    for (auto& rs : retainedSheets_) hasAdopted = hasAdopted || (rs.adopted && !rs.scope);
    std::vector<size_t> fresh;  // indices into retainedSheets_ of sheets added here
    bool seenNew = false;
    for (auto* e : all) {
        if (!isCssStyleElement(e)) {
            if (e->tagName() == "LINK" && byOwner.count(e) && seenNew) appendedOnly = false;
            continue;
        }
        auto it = byOwner.find(e);
        if (it != byOwner.end()) {
            if (seenNew) appendedOnly = false;
            RetainedSheet& rs = retainedSheets_[it->second];
            if (rs.edited) continue;
            std::string css = e->textContent();
            if (css == rs.source) continue;
            rs.sheet = parseStyleElement(e, css);
            rs.source = std::move(css);
            changed = true;
            if (s_sheetLoader) s_sheetLoader(e);
            continue;
        }
        std::string css = e->textContent();
        if (s_sheetLoader) s_sheetLoader(e);
        if (css.empty()) {
            // An empty one has a sheet too (its content may come later); it
            // changes nothing in the cascade.
            RetainedSheet rs{{}, nullptr, htmlayout::css::Origin::Author, false};
            rs.owner = e;
            retainedSheets_.push_back(std::move(rs));
            e->setStyleSheetAdded(true);
            continue;
        }
        RetainedSheet rs{parseStyleElement(e, css), nullptr, htmlayout::css::Origin::Author, false};
        rs.owner = e;
        rs.source = std::move(css);
        retainedSheets_.push_back(std::move(rs));
        fresh.push_back(retainedSheets_.size() - 1);
        e->setStyleSheetAdded(true);
        seenNew = true;
    }
    if (fresh.empty() && !changed) return false;
    if (!changed && appendedOnly && !hasAdopted) {
        // Appended after everything the document has: no reorder, and the
        // sheets already in the cascade stay.
        for (size_t i : fresh) {
            auto& rs = retainedSheets_[i];
            if (sheetApplies(rs)) cascade_.addStylesheet(rs.sheet, rs.scope, hasMediaContext_ ? &mediaContext_ : nullptr, rs.origin);
        }
        return true;
    }
    orderSheets(all);
    rebuildCascade();
    return true;
}

bool Document::hasOwnedSheet(const Element* owner) const {
    for (const auto& rs : retainedSheets_)
        if (owner && rs.owner == owner) return true;
    return false;
}

std::string Document::ownedSheetText(const Element* owner) const {
    for (const auto& rs : retainedSheets_)
        if (owner && rs.owner == owner) return rs.source;
    return {};
}

bool Document::ownedSheetDisabled(const Element* owner) const {
    for (const auto& rs : retainedSheets_)
        if (owner && rs.owner == owner) return rs.disabled;
    return false;
}

void Document::setOwnedSheetText(Element* owner, const std::string& css) {
    for (auto& rs : retainedSheets_) {
        if (!owner || rs.owner != owner) continue;
        const std::string base = rs.sheet.baseUrl, file = rs.sheet.file;
        rs.sheet = htmlayout::css::parse(css);
        rs.sheet.baseUrl = base;
        rs.sheet.file = file + " (as a script changed it)";
        rs.source = css;
        rs.edited = true;
        if (!rs.scope) {  // (one that was empty may stand out of place)
            std::vector<Element*> all;
            if (root_) collectElements(root_, all);
            orderSheets(all);
        }
        rebuildCascade();
        return;
    }
}

void Document::setOwnedSheetDisabled(Element* owner, bool disabled) {
    for (auto& rs : retainedSheets_) {
        if (!owner || rs.owner != owner || rs.disabled == disabled) continue;
        rs.disabled = disabled;
        rebuildCascade();
        return;
    }
}

void Document::forgetSheetEdit(const Element* owner) {
    for (auto& rs : retainedSheets_) {
        if (rs.owner != owner || rs.scope || !rs.edited) continue;
        rs.edited = false;
        rs.source.assign(1, '\0');  // no element's text: the reconcile reads it anew
        styleElsDirty_ = true;
    }
}

void Document::setOwnedSheetMedia(Element* owner, const std::string& media) {
    for (auto& rs : retainedSheets_) {
        if (!owner || rs.owner != owner) continue;
        rs.mediaSet = true;
        rs.media = media;
        rebuildCascade();
        return;
    }
}

std::string Document::ownedSheetBase(const Element* owner) const {
    for (const auto& rs : retainedSheets_)
        if (owner && rs.owner == owner) return rs.sheet.baseUrl;
    return {};
}

void Document::setAdoptedSheets(void* scope, const std::vector<std::string>& css) {
    retainedSheets_.erase(std::remove_if(retainedSheets_.begin(), retainedSheets_.end(),
                                         [scope](const RetainedSheet& rs) { return rs.adopted && rs.scope == scope; }),
                          retainedSheets_.end());
    for (const auto& text : css) {
        RetainedSheet rs{htmlayout::css::parse(text), scope, htmlayout::css::Origin::Author, false};
        rs.sheet.file = "an adopted style sheet";
        rs.source = text;
        rs.adopted = true;
        retainedSheets_.push_back(std::move(rs));
    }
    // A shadow root's adopted sheets follow its own; its sheets stay in the
    // order they came, so appending keeps that.
    if (!scope) {
        std::vector<Element*> all;
        if (root_) collectElements(root_, all);
        orderSheets(all);
    }
    rebuildCascade();
}

void Document::setAdoptedSheet(const htmlayout::css::Stylesheet& sheet) {
    retainedSheets_.erase(std::remove_if(retainedSheets_.begin(), retainedSheets_.end(),
                                         [](const RetainedSheet& rs) { return rs.adopted && !rs.scope; }),
                          retainedSheets_.end());
    RetainedSheet rs{sheet, nullptr, htmlayout::css::Origin::Author, false};
    rs.adopted = true;
    retainedSheets_.push_back(std::move(rs));
    std::vector<Element*> all;
    if (root_) collectElements(root_, all);
    orderSheets(all);
    rebuildCascade();
}

void Document::forgetSheetOwner(const Element* owner) {
    linkHrefs_.erase(owner);
    for (auto& rs : retainedSheets_) {
        if (rs.owner != owner) continue;
        rs.owner = nullptr;
        if (!rs.adopted) {
            rs.scope = nullptr;
            rs.disabled = true;
            sheetsStale_ = true;
            styleElsDirty_ = true;
        }
    }
    if (sheetsStale_)
        retainedSheets_.erase(std::remove_if(retainedSheets_.begin(), retainedSheets_.end(),
                                             [](const RetainedSheet& rs) {
                                                 return !rs.owner && !rs.scope && rs.disabled && !rs.linked &&
                                                        rs.origin == htmlayout::css::Origin::Author;
                                             }),
                              retainedSheets_.end());
}

void Document::forgetShadowScope(const ShadowRoot* sr, bool keepAdopted) {
    if (!sr) return;
    const size_t before = retainedSheets_.size();
    retainedSheets_.erase(std::remove_if(retainedSheets_.begin(), retainedSheets_.end(),
                                         [sr, keepAdopted](const RetainedSheet& rs) {
                                             if (rs.scope != static_cast<const void*>(sr)) return false;
                                             return !keepAdopted || !rs.adopted;
                                         }),
                          retainedSheets_.end());
    if (retainedSheets_.size() != before) {
        rebuildCascade();
    }
}

void Document::addShadowStylesheet(ShadowRoot* sr, const std::string& css, Element* owner) {
    if (!sr || (css.empty() && !owner)) return;
    // An empty <style> has a sheet too; its text may come later.
    const auto had = std::find_if(retainedSheets_.begin(), retainedSheets_.end(),
                                  [owner](const RetainedSheet& rs) { return owner && rs.owner == owner; });
    if (had != retainedSheets_.end() && (css.empty() || had->edited)) return;
    auto sheet = htmlayout::css::parse(css);
    sheet.file = "<style> in the shadow of <" + (sr->host() ? sr->host()->tagName() : std::string("?")) + ">";
    for (char& c : sheet.file) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (had != retainedSheets_.end()) {
        had->sheet = std::move(sheet);
        had->scope = static_cast<void*>(sr);
        had->source = css;
        rebuildCascade();
        return;
    }
    if (css.empty()) {
        RetainedSheet rs{std::move(sheet), static_cast<void*>(sr), htmlayout::css::Origin::Author, false};
        rs.owner = owner;
        retainedSheets_.push_back(std::move(rs));
        return;
    }
    addSheetToCascade(std::move(sheet), static_cast<void*>(sr));
    retainedSheets_.back().owner = owner;
    retainedSheets_.back().source = css;
}

}  // namespace bro::dom
