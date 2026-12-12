#include "bronze_host/host_verify.h"

#include "bronze_host/host_builder.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "engine/engine.h"
#include "platform/evdev_keymap.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

std::string toLowerCopy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool charToEvdevKey(char c, uint32_t& code, bool& shift) {
    static const char* kShifted = "~!@#$%^&*()_+{}|:\"<>?";
    static const char* kPlain   = "`1234567890-=[]\\;',./";
    static const struct { char ch; uint32_t code; } kMap[] = {
        {'1', 2}, {'2', 3}, {'3', 4}, {'4', 5}, {'5', 6}, {'6', 7}, {'7', 8}, {'8', 9}, {'9', 10}, {'0', 11},
        {'-', 12}, {'=', 13}, {'q', 16}, {'w', 17}, {'e', 18}, {'r', 19}, {'t', 20}, {'y', 21}, {'u', 22},
        {'i', 23}, {'o', 24}, {'p', 25}, {'[', 26}, {']', 27}, {'a', 30}, {'s', 31}, {'d', 32}, {'f', 33},
        {'g', 34}, {'h', 35}, {'j', 36}, {'k', 37}, {'l', 38}, {';', 39}, {'\'', 40}, {'`', 41}, {'\\', 43},
        {'z', 44}, {'x', 45}, {'c', 46}, {'v', 47}, {'b', 48}, {'n', 49}, {'m', 50}, {',', 51}, {'.', 52},
        {'/', 53}, {' ', 57}, {'\n', 28}, {'\t', 15},
    };
    shift = false;
    if (c >= 'A' && c <= 'Z') {
        shift = true;
        c = static_cast<char>(c - 'A' + 'a');
    }
    if (const char* p = std::strchr(kShifted, c); p && c != '\0') {
        shift = true;
        c = kPlain[p - kShifted];
    }
    for (const auto& m : kMap) {
        if (m.ch == c) { code = m.code; return true; }
    }
    return false;
}

uint32_t namedKeyCode(const std::string& name) {
    const std::string low = toLowerCopy(name);
    if (low == "escape" || low == "esc") return 1;
    if (low == "backspace") return 14;
    if (low == "tab") return 15;
    if (low == "enter" || low == "return") return 28;
    if (low == "space") return 57;
    if (low == "home") return 102;
    if (low == "up") return 103;
    if (low == "left") return 105;
    if (low == "right") return 106;
    if (low == "end") return 107;
    if (low == "down") return 108;
    if (low == "delete" || low == "del") return 111;
    return 0;
}

void sendPointerMove(engine::Engine& engine, float cssX, float cssY) {
    const float sx = engine.viewportWidth() > 0
                         ? static_cast<float>(engine.framePixelWidth()) / static_cast<float>(engine.viewportWidth())
                         : 1.0f;
    const float sy = engine.viewportHeight() > 0
                         ? static_cast<float>(engine.framePixelHeight()) / static_cast<float>(engine.viewportHeight())
                         : 1.0f;
    engine::Engine::DeviceInput in;
    in.kind = engine::Engine::DeviceInput::Kind::Motion;
    in.x = cssX * sx;
    in.y = cssY * sy;
    engine.injectDeviceInput(in);
}

void sendClickAt(engine::Engine& engine, float cssX, float cssY) {
    sendPointerMove(engine, cssX, cssY);
    engine.advanceTime(4.0);
    engine::Engine::DeviceInput down;
    down.kind = engine::Engine::DeviceInput::Kind::Button;
    down.code = platform::kEvdevBtnLeft;
    down.pressed = true;
    engine.injectDeviceInput(down);
    engine.advanceTime(16.0);
    engine::Engine::DeviceInput up = down;
    up.pressed = false;
    engine.injectDeviceInput(up);
}

void sendKeyTap(engine::Engine& engine, uint32_t code, bool ctrl = false, bool shift = false) {
    engine::Engine::DeviceInput k;
    k.kind = engine::Engine::DeviceInput::Kind::Key;
    if (ctrl) { k.code = 29; k.pressed = true; engine.injectDeviceInput(k); }
    if (shift) { k.code = 42; k.pressed = true; engine.injectDeviceInput(k); }
    k.code = code; k.pressed = true; engine.injectDeviceInput(k);
    k.code = code; k.pressed = false; engine.injectDeviceInput(k);
    if (shift) { k.code = 42; k.pressed = false; engine.injectDeviceInput(k); }
    if (ctrl) { k.code = 29; k.pressed = false; engine.injectDeviceInput(k); }
}

void typeAsciiIntoFocused(engine::Engine& engine, const std::string& text, bool submit) {
    sendKeyTap(engine, 30, /*ctrl=*/true);  // Ctrl+A
    sendKeyTap(engine, 14);                 // Backspace
    for (char c : text) {
        uint32_t code = 0;
        bool shift = false;
        if (charToEvdevKey(c, code, shift)) {
            sendKeyTap(engine, code, false, shift);
        }
    }
    if (submit) sendKeyTap(engine, 28);     // Enter
}

bool locateTargetCenter(engine::Engine& engine,
                        engine::DocumentView& docView,
                        const VerifyStateSummary& state,
                        const std::string& targetSpec,
                        const std::string& fallbackRole,
                        const std::string& fallbackHandle,
                        float& outX,
                        float& outY,
                        std::string* outHandle = nullptr) {
    dom::Document* doc = engine.document();
    const bool looksLikeSelector = !targetSpec.empty() &&
                                   (targetSpec[0] == '#' || targetSpec[0] == '.' || targetSpec[0] == '[' ||
                                    targetSpec.find('#') != std::string::npos);
    if (looksLikeSelector && doc) {
        if (dom::Element* el = engine.querySelector(targetSpec)) {
            const dom::AbsoluteRect r = dom::absoluteBorderBox(el);
            const float vy = r.y - engine.viewportScrollY();
            if (r.width >= 1.0f && r.height >= 1.0f) {
                outX = r.x + r.width * 0.5f;
                outY = vy + r.height * 0.5f;
                if (outHandle) {
                    const uint32_t hnum = docView.handleFor(el);
                    *outHandle = "0." + std::to_string(hnum);
                }
                return true;
            }
        }
    }
    const std::string lowSpec = toLowerCopy(targetSpec);
    for (const auto& it : state.items) {
        if (it.isWindow() || !it.hasRect || it.w < 1.0f || it.h < 1.0f) continue;
        auto selIt = state.elementSelectors.find(it.handle);
        const std::string sel = selIt != state.elementSelectors.end() ? selIt->second : "";
        const bool selMatch = !targetSpec.empty() && !sel.empty() && sel == targetSpec;
        const bool nameMatch = !targetSpec.empty() && toLowerCopy(it.name) == lowSpec &&
                               (fallbackRole.empty() || it.role == fallbackRole);
        if (selMatch || nameMatch) {
            outX = it.x + it.w * 0.5f;
            outY = it.y + it.h * 0.5f;
            if (outHandle) *outHandle = it.handle;
            return true;
        }
    }
    if (!fallbackHandle.empty()) {
        for (const auto& it : state.items) {
            if (it.handle == fallbackHandle && it.hasRect && it.w >= 1.0f && it.h >= 1.0f) {
                outX = it.x + it.w * 0.5f;
                outY = it.y + it.h * 0.5f;
                if (outHandle) *outHandle = it.handle;
                return true;
            }
        }
    }
    return false;
}

bool targetControlVisible(engine::Engine& engine,
                          const VerifyStateSummary& state,
                          const std::string& targetSpec) {
    if (targetSpec.empty()) return false;
    if ((targetSpec[0] == '#' || targetSpec[0] == '.' || targetSpec[0] == '[') && engine.document()) {
        if (dom::Element* el = engine.querySelector(targetSpec)) {
            const dom::AbsoluteRect r = dom::absoluteBorderBox(el);
            const auto& st = el->computedStyle();
            auto dit = st.find("display");
            if ((dit == st.end() || dit->second != "none") && r.width >= 1.0f && r.height >= 1.0f) return true;
        }
    }
    const std::string low = toLowerCopy(targetSpec);
    for (const auto& it : state.items) {
        if (it.isWindow() || it.flags.find('!') != std::string::npos) continue;
        if (toLowerCopy(it.name) == low) return true;
        auto sit = state.elementSelectors.find(it.handle);
        if (sit != state.elementSelectors.end() && sit->second == targetSpec) return true;
    }
    return false;
}

}  // namespace

std::vector<VerifyAction> discoverVerifyLegalActions(
    engine::Engine& engine,
    const VerifyStateSummary& st,
    const std::vector<VerifyAction>& formalWitnessActions,
    const std::unordered_set<std::string>& executedFormalSigs,
    const VerifyCallbacks& callbacks,
    std::unordered_set<std::string>& allControlSigs,
    size_t maxActions) {
    std::vector<VerifyAction> actions;

    // 1. High-priority Formal SMT Witness macro-actions whose controls are visible now
    for (const VerifyAction& wa : formalWitnessActions) {
        if (executedFormalSigs.count(wa.signature)) continue;
        bool allVis = !wa.formalAssignments.empty();
        for (const auto& [ctrl, _] : wa.formalAssignments) {
            if (!targetControlVisible(engine, st, ctrl)) { allVis = false; break; }
        }
        if (allVis && !wa.formalSubmitTarget.empty() &&
            !targetControlVisible(engine, st, wa.formalSubmitTarget)) {
            allVis = false;
        }
        if (allVis) actions.push_back(wa);
    }

    // 2. Interactive controls from @view (respecting modal dialog containment)
    for (const auto& it : st.items) {
        if (it.isWindow() || !it.hasRect || it.w < 1.0f || it.h < 1.0f) continue;
        if (it.flags.find('!') != std::string::npos) continue;
        auto scIt = st.itemScopes.find(it.handle);
        const std::string scope = scIt != st.itemScopes.end() ? scIt->second : "main";
        if (st.dialogOpen && scope != "dialog" && scope != "toast") continue;
        if (!isInteractiveRole(it.role)) continue;

        auto selIt = st.elementSelectors.find(it.handle);
        const std::string sel = selIt != st.elementSelectors.end() ? selIt->second : "";
        const std::string targetDesc = !it.name.empty() ? ("\"" + it.name + "\"") : (sel.empty() ? it.handle : sel);
        const std::string baseSig = it.role + ":" + it.name + ":" + sel;
        allControlSigs.insert(baseSig);

        if (it.role == "textbox" || it.role == "searchbox" || it.role == "spinbutton") {
            std::vector<std::string> vals;
            auto matchCorpus = [&](const std::string& k) {
                auto cit = callbacks.inputCorpus.find(k);
                if (cit != callbacks.inputCorpus.end()) vals = cit->second;
            };
            if (!sel.empty()) matchCorpus(sel);
            if (vals.empty() && !it.name.empty()) matchCorpus(it.name);
            if (vals.empty()) {
                if (it.role == "spinbutton") vals = {"0", "-1", "25"};
                else vals = {"test", "0"};
            }
            for (const std::string& v : vals) {
                if (it.hasValue && it.value == v) continue;
                VerifyAction a;
                a.kind = VerifyAction::Kind::SetText;
                a.handle = it.handle;
                a.selector = sel;
                a.role = it.role;
                a.name = it.name;
                a.value = v;
                a.submit = (it.role == "searchbox");
                a.signature = "SetText:" + baseSig + ":" + v;
                a.label = "set " + it.role + " " + targetDesc + " = \"" + v + "\"";
                a.ctlCmd = "set " + it.handle + " " + v + (a.submit ? " --submit" : "");
                actions.push_back(std::move(a));
                break;
            }
        } else if (it.role == "slider") {
            for (float frac : {0.15f, 0.85f}) {
                VerifyAction a;
                a.kind = VerifyAction::Kind::Slider;
                a.handle = it.handle;
                a.selector = sel;
                a.role = it.role;
                a.name = it.name;
                a.sliderFrac = frac;
                a.signature = "Slider:" + baseSig + ":" + (frac < 0.5f ? "lo" : "hi");
                a.label = "slide " + targetDesc + (frac < 0.5f ? " to 15%" : " to 85%");
                a.ctlCmd = "click " + it.handle;
                actions.push_back(std::move(a));
            }
        } else {
            VerifyAction a;
            a.kind = VerifyAction::Kind::Click;
            a.handle = it.handle;
            a.selector = sel;
            a.role = it.role;
            a.name = it.name;
            a.signature = "Click:" + baseSig;
            a.label = "click " + it.role + " " + targetDesc;
            a.ctlCmd = "click " + it.handle;
            actions.push_back(std::move(a));
        }

        if (it.extra.find(" of ") != std::string::npos) {
            VerifyAction sc;
            sc.kind = VerifyAction::Kind::Scroll;
            sc.handle = it.handle;
            sc.selector = sel;
            sc.role = it.role;
            sc.name = it.name;
            sc.scrollDy = 5;
            sc.signature = "Scroll:" + baseSig + ":down";
            sc.label = "scroll " + targetDesc + " down";
            sc.ctlCmd = "scroll " + it.handle + " 5";
            actions.push_back(std::move(sc));
        }
    }

    // 3. Modal Escape navigation probe
    if (st.dialogOpen) {
        VerifyAction esc;
        esc.kind = VerifyAction::Kind::Key;
        esc.keyCombo = "escape";
        esc.signature = "Key:escape";
        esc.label = "key Escape";
        esc.ctlCmd = "key escape";
        actions.push_back(std::move(esc));
    }

    // 4. Caller-provided custom actions
    if (!callbacks.customActions.empty()) {
        ev::Persistent stJs(buildVerifyStateJs(st));
        ev::Persistent vwJs(buildVerifyViewJs(st));
        Value args[2] = {stJs.get(), vwJs.get()};
        for (size_t i = 0; i < callbacks.customActions.size(); ++i) {
            const auto& ca = callbacks.customActions[i];
            bool legal = true;
            if (ev::isFunction(ca.canRunFn.get())) {
                auto r = ev::call(ca.canRunFn.get(), ev::undefined(), std::span<const Value>(args, 2));
                legal = !r.thrown && ev::toBool(r.value);
            }
            if (!legal) continue;
            VerifyAction a;
            a.kind = VerifyAction::Kind::Custom;
            a.customIndex = static_cast<int>(i);
            a.name = ca.name;
            a.signature = "Custom:" + ca.name;
            a.label = "custom " + ca.name;
            a.ctlCmd = "# custom " + ca.name;
            actions.push_back(std::move(a));
        }
    }

    if (actions.size() > maxActions) actions.resize(maxActions);
    return actions;
}

bool applyVerifyRawAction(engine::Engine& engine,
                          engine::DocumentView& docView,
                          const VerifyAction& act,
                          const VerifyStateSummary& st,
                          VerifyCallbacks& callbacks,
                          std::vector<VerifyFormalProof>& formalProofs) {
    switch (act.kind) {
        case VerifyAction::Kind::Click: {
            float x = 0, y = 0;
            const std::string spec = !act.selector.empty() ? act.selector : act.name;
            if (!locateTargetCenter(engine, docView, st, spec, act.role, act.handle, x, y)) return false;
            sendClickAt(engine, x, y);
            return true;
        }
        case VerifyAction::Kind::Slider: {
            for (const auto& it : st.items) {
                if (it.handle == act.handle && it.hasRect) {
                    sendClickAt(engine, it.x + it.w * act.sliderFrac, it.y + it.h * 0.5f);
                    return true;
                }
            }
            float x = 0, y = 0;
            const std::string spec = !act.selector.empty() ? act.selector : act.name;
            if (!locateTargetCenter(engine, docView, st, spec, act.role, act.handle, x, y)) return false;
            sendClickAt(engine, x, y);
            return true;
        }
        case VerifyAction::Kind::SetText: {
            float x = 0, y = 0;
            const std::string spec = !act.selector.empty() ? act.selector : act.name;
            if (!locateTargetCenter(engine, docView, st, spec, act.role, act.handle, x, y)) return false;
            sendClickAt(engine, x, y);
            typeAsciiIntoFocused(engine, act.value, act.submit);
            return true;
        }
        case VerifyAction::Kind::Scroll: {
            float x = 0, y = 0;
            const std::string spec = !act.selector.empty() ? act.selector : act.name;
            if (!locateTargetCenter(engine, docView, st, spec, act.role, act.handle, x, y)) return false;
            sendPointerMove(engine, x, y);
            engine::Engine::DeviceInput wh;
            wh.kind = engine::Engine::DeviceInput::Kind::Wheel;
            wh.wheelY = act.scrollDy * 120;
            engine.injectDeviceInput(wh);
            return true;
        }
        case VerifyAction::Kind::Key: {
            const uint32_t code = namedKeyCode(act.keyCombo);
            if (code == 0) return false;
            sendKeyTap(engine, code);
            return true;
        }
        case VerifyAction::Kind::FormalWitness: {
            for (const auto& [ctrl, valStr] : act.formalAssignments) {
                float x = 0, y = 0;
                if (!locateTargetCenter(engine, docView, st, ctrl, "", "", x, y)) return false;
                sendClickAt(engine, x, y);
                typeAsciiIntoFocused(engine, valStr, false);
                engine.advanceTime(8.0);
            }
            if (!act.formalSubmitTarget.empty()) {
                float sx = 0, sy = 0;
                if (locateTargetCenter(engine, docView, st, act.formalSubmitTarget, "", "", sx, sy)) {
                    sendClickAt(engine, sx, sy);
                }
            } else {
                sendKeyTap(engine, 28);
            }
            for (auto& fp : formalProofs) {
                if (fp.name == act.formalSpecName) fp.injectedIntoUi = true;
            }
            return true;
        }
        case VerifyAction::Kind::Custom: {
            if (act.customIndex < 0 || static_cast<size_t>(act.customIndex) >= callbacks.customActions.size())
                return false;
            auto& ca = callbacks.customActions[static_cast<size_t>(act.customIndex)];
            if (!ev::isFunction(ca.runFn.get())) return false;
            auto r = ev::call(ca.runFn.get(), ev::undefined(), {});
            if (r.thrown) {
                recordVerifierRuntimeFault("uncaught-error", "custom-action:" + ca.name, "",
                                           thrownValueText(r.value));
            }
            return true;
        }
    }
    return false;
}

}  // namespace bro::bronze_host
