#include "bronze_host/host_verify.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_solve.h"
#include "dom/document.h"
#include "dom/element.h"
#include "engine/engine.h"
#include "eye/eye_audit.h"
#include "eye/eye_diagnose.h"
#include "eye/eye_scene.h"

#include <brothemes/color.h>
#include <brothemes/contrast.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <sstream>
#include <unordered_set>

namespace bro::bronze_host {

namespace {

std::string toLowerCopy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trimCopy(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    const size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::string sanitizeKey(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    bool prevUnderscore = false;
    for (unsigned char ch : raw) {
        if (std::isalnum(ch)) {
            out.push_back(static_cast<char>(ch));
            prevUnderscore = false;
        } else if (!out.empty() && !prevUnderscore) {
            out.push_back('_');
            prevUnderscore = true;
        }
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out;
}

std::string styleProp(const dom::Element* el, const char* key) {
    if (!el) return {};
    const auto& st = el->computedStyle();
    auto it = st.find(key);
    return it != st.end() ? it->second : std::string{};
}

double parseCssPx(const std::string& s, double fallback) {
    if (s.empty()) return fallback;
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    return (end != s.c_str() && std::isfinite(v)) ? v : fallback;
}

bool parseCssColor(const std::string& raw, bro::themes::Color& out, float& alpha) {
    std::string s = toLowerCopy(trimCopy(raw));
    if (s.empty() || s == "none" || s == "initial" || s == "inherit") return false;
    if (s == "transparent") {
        out = bro::themes::Color(0, 0, 0, 0);
        alpha = 0.0f;
        return true;
    }
    if (s.rfind("rgba(", 0) == 0 || s.rfind("rgb(", 0) == 0) {
        const size_t lp = s.find('(');
        const size_t rp = s.rfind(')');
        if (lp != std::string::npos && rp != std::string::npos && rp > lp + 1) {
            std::string body = s.substr(lp + 1, rp - lp - 1);
            for (char& c : body) {
                if (c == ',' || c == '/') c = ' ';
            }
            std::istringstream iss(body);
            double r = 0, g = 0, b = 0, a = 1.0;
            if (iss >> r >> g >> b) {
                if (!(iss >> a)) a = 1.0;
                out = bro::themes::Color(
                    static_cast<uint8_t>(std::clamp(std::lround(r), 0L, 255L)),
                    static_cast<uint8_t>(std::clamp(std::lround(g), 0L, 255L)),
                    static_cast<uint8_t>(std::clamp(std::lround(b), 0L, 255L)),
                    static_cast<uint8_t>(std::clamp(std::lround(a * 255.0), 0L, 255L)));
                alpha = static_cast<float>(std::clamp(a, 0.0, 1.0));
                return true;
            }
        }
    }
    if (auto parsed = bro::themes::parse_color(s)) {
        out = *parsed;
        alpha = static_cast<float>(out.a) / 255.0f;
        return true;
    }
    return false;
}

bro::themes::Color compositeOver(bro::themes::Color fg, float alpha, bro::themes::Color bg) {
    const float a = std::clamp(alpha, 0.0f, 1.0f);
    const float inv = 1.0f - a;
    return bro::themes::Color(
        static_cast<uint8_t>(std::clamp(std::lround(fg.r * a + bg.r * inv), 0L, 255L)),
        static_cast<uint8_t>(std::clamp(std::lround(fg.g * a + bg.g * inv), 0L, 255L)),
        static_cast<uint8_t>(std::clamp(std::lround(fg.b * a + bg.b * inv), 0L, 255L)),
        255);
}

bro::themes::Color resolveEffectiveBg(const dom::Element* el) {
    std::vector<std::pair<bro::themes::Color, float>> layers;
    const dom::Element* cur = el;
    while (cur) {
        bro::themes::Color c;
        float a = 0.0f;
        if (parseCssColor(styleProp(cur, "background-color"), c, a) && a > 0.01f) {
            layers.emplace_back(c, a);
            if (a >= 0.99f) break;
        }
        cur = cur->parentElement();
    }
    bro::themes::Color acc(255, 255, 255, 255);
    for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
        acc = compositeOver(it->first, it->second, acc);
    }
    return acc;
}

bool isDialogElement(const dom::Element* el) {
    if (!el) return false;
    const std::string tag = toLowerCopy(el->tagName());
    const std::string role = toLowerCopy(el->getAttribute("role"));
    if (tag == "dialog" && el->hasAttribute("open")) return true;
    if (role == "dialog" || role == "alertdialog") {
        const std::string disp = toLowerCopy(styleProp(el, "display"));
        if (disp != "none") return true;
    }
    return false;
}

bool isInsideDialog(const dom::Element* el) {
    const dom::Element* cur = el;
    while (cur) {
        if (isDialogElement(cur)) return true;
        cur = cur->parentElement();
    }
    return false;
}

bool isToastElement(const dom::Element* el) {
    const dom::Element* cur = el;
    while (cur) {
        const std::string role = toLowerCopy(cur->getAttribute("role"));
        if (role == "status" || role == "alert" || role == "log") return true;
        cur = cur->parentElement();
    }
    return false;
}

bool isSurfaceControlRole(const std::string& role) {
    return role == "button" || role == "textbox" || role == "searchbox" || role == "spinbutton" ||
           role == "combobox" || role == "checkbox" || role == "radio" || role == "switch" ||
           role == "slider";
}

uint64_t fnv1aUpdate(uint64_t h, const std::string& s) {
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    h ^= 0xffULL;
    h *= 1099511628211ULL;
    return h;
}

std::string hex64(uint64_t v) {
    char buf[20];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
    return std::string(buf);
}

bool tryParseNumber(const std::string& raw, double& out) {
    std::string s = trimCopy(raw);
    if (s.empty()) return false;
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end == s.c_str() || !std::isfinite(v)) return false;
    while (*end && std::isspace(static_cast<unsigned char>(*end))) ++end;
    if (*end != '\0') return false;
    out = v;
    return true;
}

}  // namespace

bool isInteractiveRole(const std::string& role) {
    static const std::unordered_set<std::string> kRoles = {
        "button", "textbox", "searchbox", "spinbutton", "slider",
        "checkbox", "radio", "switch", "combobox", "tab",
        "menuitem", "link", "option", "summary", "treeitem",
    };
    return kRoles.count(role) > 0;
}

std::string buildVerifySelector(const dom::Element* el) {
    if (!el) return "";
    std::string s = toLowerCopy(el->tagName());
    if (!el->id().empty()) s += "#" + el->id();
    const std::string cls = trimCopy(el->getAttribute("class"));
    if (!cls.empty()) {
        std::istringstream iss(cls);
        std::string tok;
        int n = 0;
        while (iss >> tok && n < 2) {
            s += "." + tok;
            ++n;
        }
    }
    return s;
}

Value buildVerifyStateJs(const VerifyStateSummary& s) {
    ObjectBuilder o;
    {
        ev::Persistent sh(ev::fromUtf8(s.stateHash));
        o.set("stateHash", sh.get());
    }
    o.set("stepIndex", ev::fromDouble(s.stepIndex));
    o.set("windowCount", ev::fromDouble(s.windowCount));
    o.set("itemCount", ev::fromDouble(s.itemCount));
    o.set("controlCount", ev::fromDouble(s.controlCount));
    o.set("dialogOpen", ev::fromBool(s.dialogOpen));
    o.set("eyeScore", ev::fromDouble(s.eyeScore));
    o.set("minWcag", ev::fromDouble(s.minWcag));
    o.set("minApca", ev::fromDouble(s.minApca));
    o.set("audioPresent", ev::fromBool(s.audioPresent));
    o.set("audioPeakDb", ev::fromDouble(s.audioPeakDb));
    o.set("audioLufs", ev::fromDouble(s.audioLufs));
    o.set("audioSones", ev::fromDouble(s.audioSones));
    for (const auto& [k, v] : s.extractedNumFields) {
        o.set(k.c_str(), ev::fromDouble(v));
    }
    for (const auto& [k, v] : s.extractedStrFields) {
        ev::Persistent sv(ev::fromUtf8(v));
        o.set(k.c_str(), sv.get());
    }
    return o.get();
}

Value buildVerifyViewJs(const VerifyStateSummary& s) {
    ObjectBuilder o;
    {
        ev::Persistent sh(ev::fromUtf8(s.stateHash));
        o.set("stateHash", sh.get());
    }
    o.set("dialogOpen", ev::fromBool(s.dialogOpen));
    o.set("controlCount", ev::fromDouble(s.controlCount));
    o.set("items", hostArrayOf(s.items.size(), [&](size_t i) -> Value {
        const auto& it = s.items[i];
        ObjectBuilder ib;
        ev::Persistent h(ev::fromUtf8(it.handle));
        ev::Persistent r(ev::fromUtf8(it.role));
        ev::Persistent nm(ev::fromUtf8(it.name));
        ev::Persistent fl(ev::fromUtf8(it.flags));
        auto scIt = s.itemScopes.find(it.handle);
        ev::Persistent sc(ev::fromUtf8(scIt != s.itemScopes.end() ? scIt->second : "main"));
        auto selIt = s.elementSelectors.find(it.handle);
        ev::Persistent sel(ev::fromUtf8(selIt != s.elementSelectors.end() ? selIt->second : ""));
        ib.set("handle", h.get());
        ib.set("role", r.get());
        ib.set("name", nm.get());
        ib.set("flags", fl.get());
        ib.set("scope", sc.get());
        ib.set("selector", sel.get());
        ib.set("enabled", ev::fromBool(it.flags.find('!') == std::string::npos));
        ib.set("selected", ev::fromBool(it.flags.find('*') != std::string::npos));
        ib.set("focused", ev::fromBool(it.flags.find('@') != std::string::npos));
        ib.set("expanded", ev::fromBool(it.flags.find('^') != std::string::npos));
        if (it.hasValue) {
            ev::Persistent val(ev::fromUtf8(it.value));
            ib.set("value", val.get());
        } else {
            ib.set("value", ev::null());
        }
        return ib.get();
    }));
    return o.get();
}

StateAuditOutput auditCurrentState(engine::Engine& engine,
                                   engine::DocumentView& docView,
                                   const VerifyConfig& cfg,
                                   VerifyCallbacks& callbacks,
                                   const broaudio::MonitorCapture* audioCap,
                                   const broaudio::LimiterStats* limiterDelta,
                                   const std::vector<CapturedRuntimeFault>& runtimeFaults,
                                   const VerifyStateSummary* prevState,
                                   const std::string& actionLabel,
                                   int stepIndex) {
    StateAuditOutput out;
    out.state.stepIndex = stepIndex;

    engine.flush();
    engine.renderPendingScenes(true);
    engine.redrawSkippedScenes();

    dom::Document* doc = engine.document();
    engine::DocumentView::Viewport vp;
    vp.width = static_cast<float>(engine.contentWidth());
    vp.height = static_cast<float>(engine.contentHeight());
    vp.scrollX = 0.0f;
    vp.scrollY = engine.viewportScrollY();
    engine::DocumentView::Options vopt;
    vopt.window = 0;
    vopt.count = 60;
    vopt.maxLines = 400;

    if (doc) {
        docView.build(doc, vp, vopt, out.state.items);
    }
    out.state.itemCount = static_cast<int>(out.state.items.size());

    // Determine modal scope & selectors for every @view item.
    int dialogDepth = -1;
    for (const auto& it : out.state.items) {
        if (it.isWindow()) continue;
        if (dialogDepth >= 0 && it.depth <= dialogDepth) dialogDepth = -1;
        dom::Element* el = doc ? docView.resolve(doc, engine::view::elementOf(it.handle)) : nullptr;
        std::string scope = "main";
        if (it.role == "dialog" || it.role == "alertdialog" || isDialogElement(el)) {
            scope = "dialog";
            dialogDepth = it.depth;
            out.state.dialogOpen = true;
        } else if (dialogDepth >= 0 || isInsideDialog(el)) {
            scope = "dialog";
            out.state.dialogOpen = true;
        } else if (it.role == "status" || it.role == "alert" || isToastElement(el)) {
            scope = "toast";
        }
        out.state.itemScopes[it.handle] = scope;
        if (el) out.state.elementSelectors[it.handle] = buildVerifySelector(el);
        if (isInteractiveRole(it.role)) ++out.state.controlCount;
    }

    // Pillar 1: Semantic Accessibility & brothemes Non-Text / Palette Contrast.
    if (cfg.checkA11y || cfg.checkThemes) {
        std::map<std::string, int> siblingCounts;
        std::map<std::string, std::string> siblingFirstHandle;
        for (const auto& it : out.state.items) {
            if (it.isWindow()) continue;
            const bool disabled = it.flags.find('!') != std::string::npos;
            if (disabled || !isInteractiveRole(it.role)) continue;
            dom::Element* el = doc ? docView.resolve(doc, engine::view::elementOf(it.handle)) : nullptr;
            const std::string sel = out.state.elementSelectors[it.handle];
            const std::string scope = out.state.itemScopes[it.handle];

            if (cfg.checkA11y) {
                const std::string trimmedName = trimCopy(it.name);
                const bool hasAttrLabel = el && (!trimCopy(el->getAttribute("aria-label")).empty() ||
                                                 !trimCopy(el->getAttribute("title")).empty() ||
                                                 !trimCopy(el->getAttribute("placeholder")).empty());
                if (trimmedName.empty() && !hasAttrLabel) {
                    VerifyIssue iss;
                    iss.category = "a11y";
                    iss.kind = "unnamed-control";
                    iss.severity = "error";
                    iss.selector = sel;
                    iss.handle = it.handle;
                    iss.stepIndex = stepIndex;
                    iss.id = "a11y:unnamed-control:" + (sel.empty() ? it.handle : sel);
                    iss.message = "Interactive " + it.role + " " + (sel.empty() ? it.handle : sel) +
                                  " has no accessible name (missing text, aria-label, or label)";
                    if (it.hasRect) {
                        iss.hasRect = true;
                        iss.rect = {it.x, it.y, it.w, it.h};
                    }
                    out.issues.push_back(std::move(iss));
                } else if (!trimmedName.empty()) {
                    const uintptr_t parentAddr = el && el->parentElement()
                                                     ? reinterpret_cast<uintptr_t>(el->parentElement())
                                                     : 0;
                    const std::string sig = scope + "|" + std::to_string(parentAddr) + "|" +
                                            it.role + "|" + toLowerCopy(trimmedName);
                    const int c = ++siblingCounts[sig];
                    if (c == 1) {
                        siblingFirstHandle[sig] = it.handle;
                    } else if (c == 2) {
                        VerifyIssue iss;
                        iss.category = "a11y";
                        iss.kind = "ambiguous-control";
                        iss.severity = "warning";
                        iss.selector = sel;
                        iss.handle = it.handle;
                        iss.stepIndex = stepIndex;
                        iss.id = "a11y:ambiguous-control:" + it.role + ":" + toLowerCopy(trimmedName);
                        iss.message = "Duplicate sibling " + it.role + " named \"" + trimmedName +
                                      "\" (" + siblingFirstHandle[sig] + " and " + it.handle + ")";
                        out.issues.push_back(std::move(iss));
                    }
                }
            }

            // Non-text UI component surface / border contrast via bro::themes (WCAG 2.1 SC 1.4.11)
            if (cfg.checkThemes && el && isSurfaceControlRole(it.role)) {
                const bro::themes::Color parentBg = resolveEffectiveBg(el->parentElement());
                bro::themes::Color fillC, borderC;
                float fillA = 0.0f, borderA = 0.0f;
                const bool hasFill = parseCssColor(styleProp(el, "background-color"), fillC, fillA) && fillA >= 0.2f;
                const double bw = parseCssPx(styleProp(el, "border-top-width"), 0.0);
                const bool hasBorder = bw >= 0.75 &&
                                       parseCssColor(styleProp(el, "border-top-color"), borderC, borderA) &&
                                       borderA >= 0.2f;
                if (hasFill || hasBorder) {
                    bro::themes::Color effFill = hasFill ? compositeOver(fillC, fillA, parentBg) : parentBg;
                    bro::themes::Color effBorder = hasBorder ? compositeOver(borderC, borderA, parentBg) : parentBg;
                    const float wcagFill = hasFill ? bro::themes::wcag_contrast_ratio(effFill, parentBg) : 1.0f;
                    const float wcagBorder = hasBorder ? bro::themes::wcag_contrast_ratio(effBorder, parentBg) : 1.0f;
                    const float bestWcag = std::max(wcagFill, wcagBorder);
                    const bro::themes::Color tested = (wcagBorder >= wcagFill && hasBorder) ? effBorder : effFill;
                    const float apca = bro::themes::apca_contrast_abs(tested, parentBg);
                    if (bestWcag < static_cast<float>(cfg.minUiContrast)) {
                        const bro::themes::Color fixed =
                            bro::themes::adjust_contrast(tested, parentBg, static_cast<float>(cfg.minUiContrast));
                        VerifyIssue iss;
                        iss.category = "themes";
                        iss.kind = "control-surface-contrast";
                        iss.severity = (bestWcag < 2.2f) ? "error" : "warning";
                        iss.selector = sel;
                        iss.handle = it.handle;
                        iss.stepIndex = stepIndex;
                        iss.id = "themes:control-surface-contrast:" + (sel.empty() ? it.handle : sel);
                        iss.hasContrast = true;
                        iss.wcag = bestWcag;
                        iss.apca = apca;
                        iss.fgHex = bro::themes::to_hex(tested);
                        iss.bgHex = bro::themes::to_hex(parentBg);
                        iss.suggestedHex = bro::themes::to_hex(fixed);
                        if (it.hasRect) {
                            iss.hasRect = true;
                            iss.rect = {it.x, it.y, it.w, it.h};
                        }
                        char buf[240];
                        std::snprintf(buf, sizeof(buf),
                                      "Low UI control surface contrast on %s: WCAG %.2f:1 (need %.1f:1, %s on %s; suggest %s)",
                                      (sel.empty() ? it.handle : sel).c_str(), bestWcag, cfg.minUiContrast,
                                      iss.fgHex.c_str(), iss.bgHex.c_str(), iss.suggestedHex.c_str());
                        iss.message = buf;
                        out.issues.push_back(std::move(iss));
                    }
                }
            }
        }

        // Modal dialog focus escape check
        if (cfg.checkA11y && out.state.dialogOpen && doc) {
            dom::Element* active = doc->activeElement();
            if (active && active != doc->body() && active != doc->documentElement() && !isInsideDialog(active)) {
                const std::string activeSel = buildVerifySelector(active);
                VerifyIssue iss;
                iss.category = "a11y";
                iss.kind = "dialog-focus-escape";
                iss.severity = "error";
                iss.selector = activeSel;
                iss.stepIndex = stepIndex;
                iss.id = "a11y:dialog-focus-escape:" + activeSel;
                iss.message = "Modal dialog is open but keyboard focus remains outside on " + activeSel;
                out.issues.push_back(std::move(iss));
            }
        }

        // Explicit theme palette checks via bro::themes
        if (cfg.checkThemes && !callbacks.themePairs.empty()) {
            for (const auto& tp : callbacks.themePairs) {
                auto fg = bro::themes::parse_color(tp.fgHex);
                auto bg = bro::themes::parse_color(tp.bgHex);
                if (!fg || !bg) continue;
                const float ratio = bro::themes::wcag_contrast_ratio(*fg, *bg);
                const float apca = bro::themes::apca_contrast_abs(*fg, *bg);
                if (ratio < static_cast<float>(tp.minRatio)) {
                    const bro::themes::Color fixed =
                        bro::themes::adjust_contrast(*fg, *bg, static_cast<float>(tp.minRatio));
                    VerifyIssue iss;
                    iss.category = "themes";
                    iss.kind = "theme-contrast";
                    iss.severity = (ratio < 3.0f) ? "error" : "warning";
                    iss.selector = "theme:" + tp.name;
                    iss.stepIndex = stepIndex;
                    iss.id = "themes:theme-contrast:" + tp.name;
                    iss.hasContrast = true;
                    iss.wcag = ratio;
                    iss.apca = apca;
                    iss.fgHex = bro::themes::to_hex(*fg);
                    iss.bgHex = bro::themes::to_hex(*bg);
                    iss.suggestedHex = bro::themes::to_hex(fixed);
                    char buf[220];
                    std::snprintf(buf, sizeof(buf),
                                  "Theme token '%s' contrast %.2f:1 below %.1f:1 (%s on %s; suggest %s)",
                                  tp.name.c_str(), ratio, tp.minRatio,
                                  iss.fgHex.c_str(), iss.bgHex.c_str(), iss.suggestedHex.c_str());
                    iss.message = buf;
                    out.issues.push_back(std::move(iss));
                }
            }
        }
    }

    // Pillar 2: 2D Rendered DOM/Pixel & 3D SceneGraph Perceptual Critic (bro.eye)
    if (cfg.checkEye) {
        eye::EyeAuditOptions eopts;
        eopts.selector = cfg.selector;
        eopts.minContrast = cfg.minContrast;
        eopts.minApca = cfg.minApca;
        eopts.minHitTarget = cfg.minHitTarget;
        eopts.checkFrame = true;
        eopts.frameDefectsOnly = true;
        out.eyeAudit = eye::auditDocument(engine, eopts);
        out.hasEyeAudit = true;
        out.state.eyeScore = out.eyeAudit.score;
        for (const auto& eiss : out.eyeAudit.issues) {
            VerifyIssue iss;
            iss.category = "eye";
            iss.kind = eiss.kind;
            iss.severity = eiss.severity;
            iss.selector = eiss.selector;
            iss.message = eiss.message;
            iss.stepIndex = stepIndex;
            iss.id = "eye:" + eiss.kind + ":" + (eiss.selector.empty() ? "frame" : eiss.selector);
            if (eiss.rect.w > 0.0 || eiss.rect.h > 0.0) {
                iss.hasRect = true;
                iss.rect = eiss.rect;
            }
            if (eiss.hasContrast) {
                iss.hasContrast = true;
                iss.wcag = eiss.wcag;
                iss.apca = eiss.apca;
                iss.fgHex = eiss.fgHex;
                iss.bgHex = eiss.bgHex;
                out.state.minWcag = std::min(out.state.minWcag, eiss.wcag);
                out.state.minApca = std::min(out.state.minApca, std::fabs(eiss.apca));
                auto fg = bro::themes::parse_color(eiss.fgHex);
                auto bg = bro::themes::parse_color(eiss.bgHex);
                if (fg && bg) {
                    const float targetRatio = (eiss.fontSize >= 24.0) ? 3.0f : static_cast<float>(cfg.minContrast);
                    iss.suggestedHex = bro::themes::to_hex(bro::themes::adjust_contrast(*fg, *bg, targetRatio));
                }
            }
            out.issues.push_back(std::move(iss));
        }
    }

    if (cfg.checkScene) {
        std::vector<scene::SceneGraph*> scenes = engine.activeSceneGraphs();
        if (callbacks.explicitScene &&
            std::find(scenes.begin(), scenes.end(), callbacks.explicitScene) == scenes.end()) {
            scenes.push_back(callbacks.explicitScene);
        }
        for (size_t si = 0; si < scenes.size(); ++si) {
            scene::SceneGraph* sg = scenes[si];
            if (!sg) continue;
            eye::EyeSceneOptions sopts;
            sopts.render = true;
            sopts.checkFraming = false;
            const eye::EyeSceneResult sr = eye::auditScene(*sg, sopts);
            for (const auto& siss : sr.issues) {
                VerifyIssue iss;
                iss.category = "eye";
                iss.kind = siss.kind;
                iss.severity = (siss.kind == "uv-stretch" || siss.kind == "low-silhouette-contrast" ||
                                siss.kind == "under-framed" || siss.kind == "flat-lighting")
                                   ? "warning"
                                   : siss.severity;
                iss.selector = siss.nodeName.empty() ? ("scene#" + std::to_string(si)) : ("scene:" + siss.nodeName);
                iss.message = siss.message;
                iss.stepIndex = stepIndex;
                iss.id = "eye:scene:" + siss.kind + ":" + iss.selector;
                out.issues.push_back(std::move(iss));
            }
            eye::EyeDiagnoseOptions dopts;
            dopts.alwaysRender = false;
            const eye::EyeDiagnoseResult dr = eye::diagnoseScene(*sg, dopts);
            for (const auto& anom : dr.anomalies) {
                if (anom.severity != "error") continue;
                VerifyIssue iss;
                iss.category = "eye";
                iss.kind = "scene-" + anom.kind;
                iss.severity = (anom.kind == "flat_plastic" || anom.kind == "no_shadow_caster")
                                   ? "warning"
                                   : anom.severity;
                iss.selector = anom.nodeName.empty() ? ("scene#" + std::to_string(si)) : ("scene:" + anom.nodeName);
                iss.message = anom.message;
                iss.stepIndex = stepIndex;
                iss.id = "eye:scene:" + anom.kind + ":" + iss.selector;
                out.issues.push_back(std::move(iss));
            }
        }
    }

    // Pillar 3: Psychoacoustic & Signal Integrity Critic (broaudio + bro.ear)
    if (cfg.checkEar) {
        if (audioCap && audioCap->numFrames() > 0) {
            auditVerifyAudioSignal(audioCap->stereo.data(), audioCap->numFrames(), 2,
                                   audioCap->sampleRate > 0 ? audioCap->sampleRate : 48000,
                                   limiterDelta, cfg, stepIndex, out.state, out.issues,
                                   out.audioClip, out.hasAudioClip);
        } else if (callbacks.hasExplicitAudio && !callbacks.explicitAudioSamples.empty()) {
            const size_t frames = callbacks.explicitAudioSamples.size() /
                                  static_cast<size_t>(std::max(1, callbacks.explicitAudioChannels));
            auditVerifyAudioSignal(callbacks.explicitAudioSamples.data(), frames,
                                   std::max(1, callbacks.explicitAudioChannels),
                                   callbacks.explicitAudioRate, nullptr, cfg, stepIndex,
                                   out.state, out.issues, out.audioClip, out.hasAudioClip);
        }
    }

    // Pillar 4: Runtime & `<appview>` Compartment Faults
    if (cfg.checkRuntime) {
        for (const auto& rf : runtimeFaults) {
            VerifyIssue iss;
            iss.category = "runtime";
            iss.kind = rf.kind;
            iss.severity = "error";
            iss.selector = rf.compartment.empty() ? rf.origin : ("compartment:" + rf.compartment);
            iss.stepIndex = stepIndex;
            iss.id = "runtime:" + rf.kind + ":" + rf.message;
            iss.message = rf.kind + (rf.origin.empty() ? "" : " [" + rf.origin + "]") + ": " + rf.message;
            out.issues.push_back(std::move(iss));
        }
        for (Compartment* c : allCompartments()) {
            if (c && c->id != 0 && !c->dying && c->notResponding) {
                VerifyIssue iss;
                iss.category = "runtime";
                iss.kind = "compartment-unresponsive";
                iss.severity = "error";
                iss.selector = "compartment:" + c->name;
                iss.stepIndex = stepIndex;
                iss.id = "runtime:compartment-unresponsive:" + c->name;
                iss.message = "Child compartment '" + c->name + "' is unresponsive (>5s slice overrun)";
                out.issues.push_back(std::move(iss));
            }
        }
    }

    // Pillar 5: Auto-State Extraction, Canonical State Hash & Concrete Formal Invariants
    for (const auto& it : out.state.items) {
        if (it.isWindow()) continue;
        const std::string key = sanitizeKey(it.name);
        if (key.empty()) continue;
        if (it.hasValue) {
            double num = 0.0;
            if (tryParseNumber(it.value, num)) out.state.extractedNumFields[key] = num;
            else out.state.extractedStrFields[key] = it.value;
        } else if (it.role == "checkbox" || it.role == "switch" || it.role == "radio") {
            out.state.extractedNumFields[key] = (it.flags.find('*') != std::string::npos) ? 1.0 : 0.0;
        }
    }

    if (ev::isFunction(callbacks.extractStateFn.get())) {
        ev::Persistent viewJs(buildVerifyViewJs(out.state));
        Value args[1] = {viewJs.get()};
        ev::CallResult r = ev::call(callbacks.extractStateFn.get(), ev::undefined(), std::span<const Value>(args, 1));
        if (r.thrown) {
            VerifyIssue iss;
            iss.category = "formal";
            iss.kind = "extract-state-throws";
            iss.severity = "error";
            iss.stepIndex = stepIndex;
            iss.id = "formal:extract-state-throws";
            iss.message = "extractState threw: " + thrownValueText(r.value);
            out.issues.push_back(std::move(iss));
        } else if (ev::isObject(r.value)) {
            ev::Persistent stObj(r.value);
            auto keys = getSolveObjectKeys(stObj.get());
            for (const std::string& k : keys) {
                Value v = ev::getProperty(stObj.get(), k);
                if (ev::isNumber(v)) out.state.extractedNumFields[k] = ev::toDouble(v);
                else if (ev::isBool(v)) out.state.extractedNumFields[k] = ev::toBool(v) ? 1.0 : 0.0;
                else if (ev::isString(v)) out.state.extractedStrFields[k] = ev::toUtf8(v);
            }
        }
    }

    // Canonical 64-bit FNV-1a state hash over semantic @view structure + extracted state
    uint64_t h = 14695981039346656037ULL;
    h = fnv1aUpdate(h, out.state.dialogOpen ? "D1" : "D0");
    for (const auto& it : out.state.items) {
        if (it.isWindow()) continue;
        h = fnv1aUpdate(h, it.role);
        h = fnv1aUpdate(h, it.name);
        h = fnv1aUpdate(h, out.state.itemScopes[it.handle]);
        std::string structuralFlags;
        if (it.flags.find('!') != std::string::npos) structuralFlags.push_back('!');
        if (it.flags.find('*') != std::string::npos) structuralFlags.push_back('*');
        if (it.flags.find('^') != std::string::npos) structuralFlags.push_back('^');
        h = fnv1aUpdate(h, structuralFlags);
        if (it.hasValue) h = fnv1aUpdate(h, it.value);
    }
    for (const auto& [k, v] : out.state.extractedNumFields) {
        h = fnv1aUpdate(h, k);
        char nb[48];
        std::snprintf(nb, sizeof(nb), "%.4g", v);
        h = fnv1aUpdate(h, nb);
    }
    for (const auto& [k, v] : out.state.extractedStrFields) {
        h = fnv1aUpdate(h, k);
        h = fnv1aUpdate(h, v);
    }
    out.state.stateHash = hex64(h);

    // Evaluate concrete JS state/transition invariants
    if (cfg.checkInvariants && !callbacks.invariants.empty()) {
        ev::Persistent curJs(buildVerifyStateJs(out.state));
        ev::Persistent prevJs(prevState ? buildVerifyStateJs(*prevState) : ev::null());
        ev::Persistent actJs(ev::fromUtf8(actionLabel));
        for (const auto& inv : callbacks.invariants) {
            if (!ev::isFunction(inv.fn.get())) continue;
            Value args[3] = {curJs.get(), prevJs.get(), actJs.get()};
            ev::CallResult r = ev::call(inv.fn.get(), ev::undefined(), std::span<const Value>(args, 3));
            bool ok = !r.thrown && ev::toBool(r.value);
            if (!ok) {
                out.formalInvariantFailed = true;
                VerifyIssue iss;
                iss.category = "formal";
                iss.kind = r.thrown ? "invariant-throws" : "invariant-violation";
                iss.severity = inv.severity;
                iss.selector = "invariant:" + inv.name;
                iss.stepIndex = stepIndex;
                iss.id = "formal:" + iss.kind + ":" + inv.name;
                iss.message = r.thrown
                                  ? ("Invariant '" + inv.name + "' threw: " + thrownValueText(r.value))
                                  : ("Invariant '" + inv.name + "' failed after action: " +
                                     (actionLabel.empty() ? "(initial state)" : actionLabel));
                out.issues.push_back(std::move(iss));
            }
        }
    }

    for (auto& iss : out.issues) {
        iss.stateHash = out.state.stateHash;
    }
    return out;
}

}  // namespace bro::bronze_host
