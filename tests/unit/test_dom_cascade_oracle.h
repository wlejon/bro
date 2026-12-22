#pragma once

// Direct Real-Code DOM / CSS Cascade Incremental Invalidation Oracle:
// Drives the REAL bro::dom::Document + Element + StyleProxy + htmlayout::css::Cascade
// across single-step, targeted, and seeded multi-step DOM/CSS/focus/hover/media/
// stylesheet/structural mutations, and verifies after EVERY step that incremental
// resolveStyles() + performLayout() produces IDENTICAL ComputedStyle (every key &
// value on every element) and IDENTICAL LayoutBox geometry compared to a fresh
// from-scratch Document::parse() + resolveStyles() + performLayout() of the exact
// same live DOM state.

#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_ref_adapter.h"
#include "dom/serialize.h"
#include "dom/text_node.h"
#include "engine/input_common.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

namespace bro::dom_oracle {

namespace detail {

struct OracleTextMetrics : htmlayout::layout::TextMetrics {
    float measureWidth(std::string_view text, std::string_view, float fontSize, std::string_view) override {
        return static_cast<float>(text.size()) * (fontSize * 0.55f);
    }
    float lineHeight(std::string_view, float fontSize, std::string_view) override {
        return fontSize * 1.25f;
    }
};

void collectElements(dom::Node* n, std::vector<dom::Element*>& out) {
    if (!n) return;
    if (n->nodeType() == dom::NodeType::Element) {
        out.push_back(static_cast<dom::Element*>(n));
    }
    for (dom::Node* c : n->childNodes()) collectElements(c, out);
}

std::string elemLabel(const dom::Element* el) {
    std::string s = el->tagName();
    if (!el->id().empty()) s += "#" + el->id();
    const std::string cls = el->getAttribute("class");
    if (!cls.empty()) s += "." + cls;
    return s;
}

bool compareElementTreesExact(const dom::Document& incDoc, const dom::Document& freshDoc,
                              std::string& diffOut) {
    std::vector<dom::Element*> incEls, freshEls;
    collectElements(incDoc.documentElement(), incEls);
    collectElements(freshDoc.documentElement(), freshEls);
    if (incEls.size() != freshEls.size()) {
        diffOut = "element count mismatch: inc=" + std::to_string(incEls.size()) +
                  " fresh=" + std::to_string(freshEls.size());
        return false;
    }
    for (size_t i = 0; i < incEls.size(); ++i) {
        const dom::Element* a = incEls[i];
        const dom::Element* b = freshEls[i];
        if (a->tagName() != b->tagName() || a->id() != b->id()) {
            diffOut = "tree order mismatch at idx " + std::to_string(i) + ": " +
                      elemLabel(a) + " vs " + elemLabel(b);
            return false;
        }
        const auto& sa = a->computedStyle();
        const auto& sb = b->computedStyle();
        for (const auto& [k, va] : sa) {
            auto it = sb.find(k);
            if (it == sb.end()) {
                diffOut = elemLabel(a) + " stale computed property '" + k + "'='" + va + "' (absent in fresh)";
                return false;
            }
            if (it->second != va) {
                diffOut = elemLabel(a) + " property '" + k + "' mismatch: inc='" + va +
                          "' vs fresh='" + it->second + "'";
                return false;
            }
        }
        for (const auto& [k, vb] : sb) {
            if (sa.find(k) == sa.end()) {
                diffOut = elemLabel(a) + " missing computed property '" + k + "'='" + vb + "'";
                return false;
            }
        }
        // Generated content (::before / ::after) exact equality check
        for (const char* which : {"before", "after"}) {
            const std::string w(which);
            if (a->hasPseudo(w) != b->hasPseudo(w) || a->pseudoContent(w) != b->pseudoContent(w)) {
                diffOut = elemLabel(a) + "::" + w + " mismatch: active=" +
                          std::to_string(a->hasPseudo(w)) + "/" + std::to_string(b->hasPseudo(w)) +
                          " content='" + a->pseudoContent(w) + "'/'" + b->pseudoContent(w) + "'";
                return false;
            }
            if (a->hasPseudo(w)) {
                const auto& psa = a->pseudoStyle(w);
                const auto& psb = b->pseudoStyle(w);
                for (const auto& [k, va] : psa) {
                    auto it = psb.find(k);
                    if (it == psb.end() || it->second != va) {
                        diffOut = elemLabel(a) + "::" + w + " style '" + k + "' mismatch: inc='" + va +
                                  "' vs fresh='" + (it == psb.end() ? "<missing>" : it->second) + "'";
                        return false;
                    }
                }
                for (const auto& [k, vb] : psb) {
                    if (psa.find(k) == psa.end()) {
                        diffOut = elemLabel(a) + "::" + w + " missing style '" + k + "'='" + vb + "'";
                        return false;
                    }
                }
            }
        }
        auto eqBox = [&](const char* prefix, const htmlayout::layout::LayoutBox& ba,
                         const htmlayout::layout::LayoutBox& bb) -> bool {
            auto eqF = [&](const char* f, float va, float vb) {
                if (!std::isfinite(va) || !std::isfinite(vb) || std::fabs(va - vb) > 1e-4f) {
                    char buf[256];
                    std::snprintf(buf, sizeof(buf), "%s %s.%s mismatch: inc=%.5f vs fresh=%.5f",
                                  elemLabel(a).c_str(), prefix, f, va, vb);
                    diffOut = buf;
                    return false;
                }
                return true;
            };
            return eqF("x", ba.contentRect.x, bb.contentRect.x) &&
                   eqF("y", ba.contentRect.y, bb.contentRect.y) &&
                   eqF("w", ba.contentRect.width, bb.contentRect.width) &&
                   eqF("h", ba.contentRect.height, bb.contentRect.height) &&
                   eqF("mL", ba.margin.left, bb.margin.left) &&
                   eqF("mR", ba.margin.right, bb.margin.right) &&
                   eqF("mT", ba.margin.top, bb.margin.top) &&
                   eqF("mB", ba.margin.bottom, bb.margin.bottom) &&
                   eqF("pL", ba.padding.left, bb.padding.left) &&
                   eqF("pR", ba.padding.right, bb.padding.right) &&
                   eqF("pT", ba.padding.top, bb.padding.top) &&
                   eqF("pB", ba.padding.bottom, bb.padding.bottom) &&
                   eqF("bL", ba.border.left, bb.border.left) &&
                   eqF("bR", ba.border.right, bb.border.right) &&
                   eqF("bT", ba.border.top, bb.border.top) &&
                   eqF("bB", ba.border.bottom, bb.border.bottom);
        };
        if (!eqBox("box", a->layoutBox(), b->layoutBox())) return false;
        for (const char* which : {"before", "after"}) {
            const std::string w(which);
            if (a->hasPseudo(w) && !eqBox(("::" + w + " box").c_str(), a->pseudoBox(w), b->pseudoBox(w))) {
                return false;
            }
        }
    }
    return true;
}

struct HoverResetGuard {
    ~HoverResetGuard() { dom::ElementRefAdapter::setHoveredElement(nullptr); }
};

// Call Engine's production scoped hover invalidation directly (src/engine/input_common.cpp).
void setHoverLikeEngine(dom::Document& doc, dom::Element*& curHover, dom::Element* target) {
    if (curHover == target) return;
    bro::engine::markHoverChainDirty(doc.cascade(), curHover, target);
    curHover = target;
    dom::ElementRefAdapter::setHoveredElement(target);
}

struct XorShift64 {
    uint64_t s;
    uint64_t next() {
        uint64_t x = s;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        s = x;
        return x;
    }
    size_t idx(size_t n) { return static_cast<size_t>(next() % n); }
};

constexpr const char* kRichCascadeHtml = R"HTML(
<html><head><style id="base-style">
  html, body, div, section, ul, li, span { display: block; }
  span { display: inline; }
  body { margin: 0; width: 760px; color: rgb(20, 20, 20); font-size: 16px; --accent: rgb(10, 90, 200); --pad: 8px; color-scheme: light dark; }
  .theme-dark { --accent: rgb(220, 140, 30); color: rgb(230, 230, 230); font-size: 18px; }
  .theme-dark .card { padding-left: 18px; background-color: rgb(30, 34, 40); }
  #panel .item { width: 180px; padding-left: var(--pad, 4px); border-left-style: solid; border-left-width: 2px; border-left-color: var(--accent, rgb(0, 0, 0)); }
  .lead + .item { width: 240px; margin-left: 12px; }
  .flag ~ .item { color: rgb(180, 30, 40); }
  li:first-child { padding-top: 10px; }
  li:last-child { padding-bottom: 14px; }
  li:nth-child(even) { background-color: rgb(240, 244, 248); }
  li:only-child { width: 310px; }
  .empty-box:empty { height: 6px; background-color: rgb(200, 200, 200); }
  .empty-box { height: 28px; }
  .card:has(.armed) { border-left-width: 6px; border-left-style: solid; }
  .card:has(> .badge) { padding-top: 12px; }
  .item:has(+ .warn) { margin-bottom: 16px; }
  .card:has(:focus) { background-color: rgb(255, 250, 220); }
  .card:has([data-hot="1"]) { width: 340px; }
  .card:has(:hover) { border-right-width: 4px; border-right-style: solid; }
  .row:hover .label { color: rgb(0, 150, 80); }
  .chip:hover + .sib { padding-left: 22px; }
  .card:has(.empty-box:empty) { padding-bottom: 11px; }
  .empty-box:empty + .row { margin-top: 13px; }
  .btn:focus + .cursor { padding-right: 17px; }
  .btn:focus ~ .badge { margin-right: 14px; }
  .list:focus-within .cursor { width: 220px; background-color: rgb(210, 230, 255); }
  .btn:focus { width: 150px; color: rgb(255, 255, 255); }
  [data-state="on"] { width: 260px; color: light-dark(rgb(12, 34, 56), rgb(210, 220, 230)); }
  .sys-box { background-color: Canvas; color: CanvasText; }
  .rem-box { width: 10rem; padding-left: 1rem; }
  #special-id { background-color: rgb(88, 12, 144); }
  #special-id .label { color: rgb(250, 200, 10); }
  .card:has(#special-id) { margin-top: 9px; }
  .badge::before { content: attr(data-tag); color: var(--accent, rgb(0, 0, 0)); }
  @media (min-width: 600px) { .resp { width: 400px; } }
  @media (max-width: 599px) { .resp { width: 200px; } }
  @media (prefers-color-scheme: dark) { .resp { padding-left: 24px; } }
</style></head>
<body>
  <section id="panel" class="card list">
    <div id="i0" class="item lead chip" data-state="off"><span id="lbl0" class="label">zero</span></div>
    <div id="i1" class="item sib btn" data-hot="0"><span id="lbl1" class="label">one</span></div>
    <div id="i2" class="item cursor warn" data-state="on">two</div>
    <div id="i3" class="item badge" data-tag="v1">three</div>
    <div id="eb" class="empty-box"></div>
    <div id="row0" class="row"><span id="rlbl" class="label">row label</span></div>
    <div id="resp0" class="resp sys-box rem-box">responsive</div>
    <ul id="ul0">
      <li id="li0" class="item">a</li>
      <li id="li1" class="item">b</li>
      <li id="li2" class="item">c</li>
    </ul>
  </section>
  <section id="panel2" class="card">
    <div id="p2c0" class="item">alt</div>
  </section>
</body></html>
)HTML";

constexpr const char* kForcedInheritHtml = R"HTML(
<html><head><style>
  html, body, div { display: block; }
  body { margin: 0; width: 600px; }
  .outer { border-left-style: solid; border-left-width: 3px; border-left-color: rgb(10, 20, 30); padding-left: 8px; }
  .mid { border-left-style: solid; border-left-width: 3px; border-left-color: inherit; }
  .leaf { border-left-style: solid; border-left-width: 3px; border-left-color: inherit; width: 120px; height: 20px; }
</style></head>
<body><div id="o" class="outer"><div id="m" class="mid"><div id="l" class="leaf">x</div></div></div></body></html>
)HTML";

}  // namespace detail

inline int runDomCascadeInvalidationOracle() {
    using namespace detail;
    std::cout << "[dom-oracle] Real Document/Cascade incremental invalidation vs fresh-parse oracle" << std::endl;
    int failures = 0;
    size_t checks = 0;
    OracleTextMetrics metrics;

    HoverResetGuard hoverGuard;

    auto verifyDocMatchesFresh = [&](const char* tag, dom::Document& doc,
                                     float vpW, float vpH, const std::string& scheme,
                                     dom::Element* curFocus, dom::Element* curHover) {
        // Incremental pass (exactly mirroring Engine's frame pass: skips resolveStyles when clean!)
        if (doc.isDirty() || !doc.layoutRoot()) {
            doc.resolveStyles();
            if (doc.isLayoutDirty() || doc.isStructureDirty() || !doc.layoutRoot()) {
                doc.performLayout(vpW, vpH, metrics);
            }
            doc.clearDirty();
            doc.noteLayoutCurrent();
        }

        // Independent fresh-parse oracle of the exact live DOM tree + media/focus/hover state!
        const std::string html = dom::serializeHtmlNode(doc.documentElement());
        const std::string focusId = curFocus ? curFocus->id() : std::string();
        const std::string hoverId = curHover ? curHover->id() : std::string();

        dom::Document fresh;
        fresh.setMediaViewport(vpW, vpH);
        fresh.setMediaColorScheme(scheme);
        fresh.parse(html);
        if (!focusId.empty()) {
            if (dom::Element* fe = fresh.getElementById(focusId)) fresh.setActiveElement(fe);
        }
        dom::ElementRefAdapter::setHoveredElement(
            !hoverId.empty() ? fresh.getElementById(hoverId) : nullptr);
        fresh.resolveStyles();
        fresh.performLayout(vpW, vpH, metrics);
        fresh.clearDirty();

        // Restore live document's hovered element!
        dom::ElementRefAdapter::setHoveredElement(curHover);

        std::string diff;
        ++checks;
        if (!compareElementTreesExact(doc, fresh, diff)) {
            if (failures < 20) {
                std::cerr << "  FAIL [dom-oracle] " << tag << ": " << diff << std::endl;
            }
            ++failures;
        }
    };

    // 1. Targeted single-step & multi-step transitions across every invalidation mechanism
    {
        dom::Document doc;
        float vpW = 800.0f, vpH = 600.0f;
        std::string scheme = "light";
        dom::Element* curHover = nullptr;
        doc.setMediaViewport(vpW, vpH);
        doc.setMediaColorScheme(scheme);
        doc.parse(kRichCascadeHtml);
        verifyDocMatchesFresh("initial", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        auto byId = [&](const char* id) { return doc.getElementById(id); };

        // (a) Ancestor class toggle affecting descendants + custom properties + inherited color/font-size
        byId("panel")->setAttribute("class", "card list theme-dark");
        verifyDocMatchesFresh("ancestor_theme_dark_on", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        byId("panel")->setAttribute("class", "card list");
        verifyDocMatchesFresh("ancestor_theme_dark_off", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // (b) Sibling combinators (+ and ~)
        byId("i0")->setAttribute("class", "item flag chip");
        verifyDocMatchesFresh("sibling_lead_off_flag_on", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        byId("i0")->setAttribute("class", "item lead chip");
        verifyDocMatchesFresh("sibling_flag_off_lead_on", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // (c) :has(.armed), :has(> .badge), :has(+ .warn), :has([data-hot="1"])
        byId("i1")->setAttribute("class", "item sib btn armed");
        verifyDocMatchesFresh("has_armed_on", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        byId("i1")->setAttribute("data-hot", "1");
        verifyDocMatchesFresh("has_attr_hot_on", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        byId("i2")->setAttribute("class", "item cursor");
        verifyDocMatchesFresh("has_next_sibling_warn_off", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        byId("i1")->setAttribute("class", "item sib btn");
        byId("i1")->setAttribute("data-hot", "0");
        verifyDocMatchesFresh("has_armed_and_hot_off", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // (d) Focus & :focus-within & :has(:focus)
        doc.setActiveElement(byId("i1"));
        verifyDocMatchesFresh("focus_i1", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        doc.setActiveElement(nullptr);
        verifyDocMatchesFresh("focus_clear", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // (e) Scoped :hover (.row:hover .label, .chip:hover + .sib, .card:has(:hover))
        setHoverLikeEngine(doc, curHover, byId("rlbl"));
        verifyDocMatchesFresh("hover_row_label", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        setHoverLikeEngine(doc, curHover, byId("i0"));
        verifyDocMatchesFresh("hover_chip_sibling", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        setHoverLikeEngine(doc, curHover, nullptr);
        verifyDocMatchesFresh("hover_clear", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // (f) Inline style mutations: paint-only, layout-affecting, custom property, inherited color
        byId("panel")->style().setProperty("--accent", "rgb(99, 11, 222)");
        byId("panel")->style().setProperty("--pad", "19px");
        verifyDocMatchesFresh("inline_custom_props", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        byId("i0")->style().setProperty("background-color", "rgb(11, 22, 33)");
        verifyDocMatchesFresh("inline_paint_only", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        byId("i0")->style().setProperty("width", "275px");
        verifyDocMatchesFresh("inline_layout_width", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // (g) Structural mutations: :empty, :first-child/:last-child/:nth-child/:only-child, subtree reparenting
        dom::Element* ebChild = doc.createElement("span");
        ebChild->setAttribute("id", "eb_ch");
        byId("eb")->appendChild(ebChild);
        verifyDocMatchesFresh("struct_empty_to_nonempty", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        byId("eb")->removeChild(ebChild);
        verifyDocMatchesFresh("struct_nonempty_to_empty", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        dom::Element* ul0 = byId("ul0");
        dom::Element* liNew = doc.createElement("li");
        liNew->setAttribute("id", "li_pre");
        liNew->setAttribute("class", "item");
        ul0->insertBefore(liNew, byId("li0"));
        verifyDocMatchesFresh("struct_prepend_nth_child", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // Remove down to 1 child (:only-child triggers!)
        ul0->removeChild(byId("li0"));
        ul0->removeChild(byId("li1"));
        ul0->removeChild(byId("li2"));
        verifyDocMatchesFresh("struct_only_child", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // Reparent styled subtree from panel -> panel2 (tests StyledPlace moved-subtree invalidation!)
        dom::Element* movedRow = byId("row0");
        byId("panel2")->appendChild(movedRow);
        verifyDocMatchesFresh("struct_reparent_subtree", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // (h) Media viewport & prefers-color-scheme transitions (light-dark + system colors + @media)
        vpW = 500.0f;
        doc.setMediaViewport(vpW, vpH);
        verifyDocMatchesFresh("media_narrow_vp", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        scheme = "dark";
        doc.setMediaColorScheme(scheme);
        verifyDocMatchesFresh("media_dark_scheme", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // (i) Runtime <style> insertion, text mutation, and removal
        dom::Element* headEl = doc.querySelector("head");
        dom::Element* dynStyle = doc.createElement("style");
        dynStyle->setAttribute("id", "dyn-style");
        dom::TextNode* styleText = doc.createTextNode(".item { margin-top: 7px; }");
        dynStyle->appendChild(styleText);
        if (headEl) headEl->appendChild(dynStyle);
        verifyDocMatchesFresh("runtime_style_append", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        styleText->setData(".item { margin-top: 15px; padding-right: 9px; }");
        verifyDocMatchesFresh("runtime_style_edit", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        if (headEl) headEl->removeChild(dynStyle);
        verifyDocMatchesFresh("runtime_style_remove", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // (j) Dynamic `id` attribute change (#special-id, #special-id .label, .card:has(#special-id))
        byId("i0")->setAttribute("id", "special-id");
        verifyDocMatchesFresh("attr_id_to_special", doc, vpW, vpH, scheme, doc.activeElement(), curHover);
        byId("special-id")->setAttribute("id", "i0");
        verifyDocMatchesFresh("attr_id_restore", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // (k) Attribute removal + inline `style` attribute setAttribute
        byId("i2")->removeAttribute("data-state");
        verifyDocMatchesFresh("attr_remove_data_state", doc, vpW, vpH, scheme, doc.activeElement(), curHover);
        byId("i2")->setAttribute("style", "padding-left: 33px; color: rgb(7, 8, 9);");
        verifyDocMatchesFresh("attr_style_set", doc, vpW, vpH, scheme, doc.activeElement(), curHover);
        byId("i2")->removeAttribute("style");
        verifyDocMatchesFresh("attr_style_remove", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // (l) :empty with TextNode insert -> clear to "" -> restore -> remove
        dom::TextNode* ebTxt = doc.createTextNode("hi");
        byId("eb")->appendChild(ebTxt);
        verifyDocMatchesFresh("empty_text_insert", doc, vpW, vpH, scheme, doc.activeElement(), curHover);
        ebTxt->setData("");
        verifyDocMatchesFresh("empty_text_cleared", doc, vpW, vpH, scheme, doc.activeElement(), curHover);
        ebTxt->setData("back");
        verifyDocMatchesFresh("empty_text_restored", doc, vpW, vpH, scheme, doc.activeElement(), curHover);
        byId("eb")->removeChild(ebTxt);
        verifyDocMatchesFresh("empty_text_removed", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // (m) Same-parent child reorder (tests :first-child/:last-child/:nth-child & StyledPlace index!)
        dom::Element* liA = doc.createElement("li"); liA->setAttribute("id", "liA"); liA->setAttribute("class", "item");
        dom::Element* liB = doc.createElement("li"); liB->setAttribute("id", "liB"); liB->setAttribute("class", "item");
        ul0->appendChild(liA);
        ul0->appendChild(liB);
        verifyDocMatchesFresh("reorder_setup", doc, vpW, vpH, scheme, doc.activeElement(), curHover);
        ul0->insertBefore(liB, ul0->childNodes().front());
        verifyDocMatchesFresh("reorder_move_last_to_first", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // (n) Root font-size change propagating `rem` units to deep descendants!
        doc.documentElement()->style().setProperty("font-size", "24px");
        verifyDocMatchesFresh("root_font_size_rem_grow", doc, vpW, vpH, scheme, doc.activeElement(), curHover);
        doc.documentElement()->style().setProperty("font-size", "16px");
        verifyDocMatchesFresh("root_font_size_rem_restore", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        // (o) ::before attr(data-tag) update on badge
        byId("i3")->setAttribute("data-tag", "v2");
        verifyDocMatchesFresh("pseudo_before_attr_update", doc, vpW, vpH, scheme, doc.activeElement(), curHover);

        dom::ElementRefAdapter::setHoveredElement(nullptr);
    }

    // 2. Forced-inherit (`border-left-color: inherit`) multi-level propagation check
    {
        dom::Document doc;
        doc.setMediaViewport(600.0f, 400.0f);
        doc.setMediaColorScheme("light");
        doc.parse(kForcedInheritHtml);
        verifyDocMatchesFresh("forced_inherit_init", doc, 600.0f, 400.0f, "light", nullptr, nullptr);

        doc.getElementById("o")->style().setProperty("border-left-color", "rgb(200, 50, 60)");
        verifyDocMatchesFresh("forced_inherit_outer_inline_change", doc, 600.0f, 400.0f, "light", nullptr, nullptr);

        doc.getElementById("m")->style().setProperty("border-left-color", "rgb(5, 180, 90)");
        verifyDocMatchesFresh("forced_inherit_mid_override", doc, 600.0f, 400.0f, "light", nullptr, nullptr);

        doc.getElementById("m")->style().removeProperty("border-left-color");
        verifyDocMatchesFresh("forced_inherit_mid_restore", doc, 600.0f, 400.0f, "light", nullptr, nullptr);

        // Inline forced-inherit with NO <style> forced-inherit rule (regression for StyleShareKey bypass!)
        dom::Document inlineDoc;
        inlineDoc.setMediaViewport(600.0f, 400.0f);
        inlineDoc.setMediaColorScheme("light");
        inlineDoc.parse(
            "<html><head><style>"
            "  html, body, div { display: block; }"
            "  body { margin: 0; width: 600px; }"
            "  .p { border-left-style: solid; border-left-width: 3px; border-left-color: rgb(10, 20, 30); }"
            "  .c { border-left-style: solid; border-left-width: 3px; width: 100px; height: 20px; }"
            "</style></head>"
            "<body><div id='p' class='p'><div id='c' class='c'>x</div></div></body></html>");
        inlineDoc.getElementById("c")->style().setProperty("border-left-color", "inherit");
        verifyDocMatchesFresh("inline_forced_inherit_init", inlineDoc, 600.0f, 400.0f, "light", nullptr, nullptr);
        inlineDoc.getElementById("p")->style().setProperty("border-left-color", "rgb(210, 45, 75)");
        verifyDocMatchesFresh("inline_forced_inherit_parent_mutated", inlineDoc, 600.0f, 400.0f, "light", nullptr, nullptr);
    }

    // 3. Seeded deterministic multi-step random mutation fuzzer (60 trials x 5 steps = 300 chained checks!)
    {
        XorShift64 rng{0xC05CADE2026ULL};
        const char* targetIds[] = {"panel", "i0", "i1", "i2", "i3", "eb", "row0", "rlbl", "resp0", "li0", "li1", "li2", "panel2", "p2c0"};
        const char* classes[] = {"item", "item lead chip", "item flag", "item sib btn armed", "item warn cursor", "card list theme-dark", "card list"};
        const char* colors[] = {"rgb(10, 20, 30)", "rgb(200, 40, 80)", "rgb(40, 160, 90)"};
        const char* widths[] = {"120px", "230px", "auto"};

        for (int trial = 0; trial < 60; ++trial) {
            dom::Document doc;
            float vpW = 800.0f, vpH = 600.0f;
            std::string scheme = "light";
            dom::Element* curHover = nullptr;
            doc.setMediaViewport(vpW, vpH);
            doc.setMediaColorScheme(scheme);
            doc.parse(kRichCascadeHtml);
            doc.resolveStyles();
            doc.performLayout(vpW, vpH, metrics);
            doc.clearDirty();

            for (int step = 0; step < 5; ++step) {
                dom::Element* el = doc.getElementById(targetIds[rng.idx(sizeof(targetIds) / sizeof(targetIds[0]))]);
                if (!el) continue;
                const uint64_t act = rng.next() % 9;
                if (act == 0) {
                    el->setAttribute("class", classes[rng.idx(sizeof(classes) / sizeof(classes[0]))]);
                } else if (act == 1) {
                    el->setAttribute("data-state", (rng.next() & 1) ? "on" : "off");
                    el->setAttribute("data-hot", (rng.next() & 1) ? "1" : "0");
                } else if (act == 2) {
                    el->style().setProperty("--accent", colors[rng.idx(3)]);
                } else if (act == 3) {
                    el->style().setProperty("width", widths[rng.idx(3)]);
                } else if (act == 4) {
                    el->style().setProperty("color", colors[rng.idx(3)]);
                } else if (act == 5) {
                    doc.setActiveElement((rng.next() & 1) ? el : nullptr);
                } else if (act == 6) {
                    setHoverLikeEngine(doc, curHover, (rng.next() & 1) ? el : nullptr);
                } else if (act == 7) {
                    vpW = (rng.next() & 1) ? 480.0f : 820.0f;
                    scheme = (rng.next() & 1) ? "dark" : "light";
                    doc.setMediaViewport(vpW, vpH);
                    doc.setMediaColorScheme(scheme);
                } else if (el->tagName() == "UL" || el->id() == "panel" || el->id() == "panel2") {
                    dom::Element* child = doc.createElement(el->tagName() == "UL" ? "li" : "div");
                    child->setAttribute("id", "fz_" + std::to_string(trial) + "_" + std::to_string(step));
                    child->setAttribute("class", (rng.next() & 1) ? "item armed" : "item warn");
                    el->appendChild(child);
                }
                const std::string tag = "fuzz_t" + std::to_string(trial) + "_s" + std::to_string(step);
                verifyDocMatchesFresh(tag.c_str(), doc, vpW, vpH, scheme, doc.activeElement(), curHover);
            }
            dom::ElementRefAdapter::setHoveredElement(nullptr);
        }
    }

    // 4. Negative oracle sanity test: mutate class on `a` WITHOUT calling resolveStyles() ->
    //    stale incremental state MUST be caught by compareElementTreesExact!
    {
        dom::Document a, b;
        a.setMediaViewport(800.0f, 600.0f);
        b.setMediaViewport(800.0f, 600.0f);
        a.parse(kRichCascadeHtml);
        b.parse(kRichCascadeHtml);
        a.resolveStyles(); a.performLayout(800.0f, 600.0f, metrics);
        a.getElementById("panel")->setAttribute("class", "card list theme-dark"); // deliberately omit resolveStyles!
        b.getElementById("panel")->setAttribute("class", "card list theme-dark");
        b.resolveStyles(); b.performLayout(800.0f, 600.0f, metrics);
        std::string diff;
        if (compareElementTreesExact(a, b, diff)) {
            std::cerr << "  FAIL [dom-oracle]: negative sanity check did not detect style mismatch!" << std::endl;
            ++failures;
        }
    }

    if (failures == 0) {
        std::cout << "  verified " << checks << " DOM/CSS cascade incremental-vs-fresh equivalence checks (+ negative check)"
                  << std::endl;
    }
    return failures;
}

}  // namespace bro::dom_oracle
