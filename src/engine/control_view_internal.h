#pragma once

#include "engine/agent_view.h"
#include "engine/control.h"
#include "engine/control_view_fetch.h"
#include "engine/view_document.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace bro::engine::control_view {

struct WinInfo {
    int n = 0;
    uint64_t id = 0;
    uint32_t pid = 0;
    std::string appId, title;
    float x = 0, y = 0, w = 0, h = 0;  // screen CSS px
    bool focused = false, minimized = false;
};

// An app's last view as it sent it (its own coordinates, handles 0.M).
struct AppCache {
    uint64_t rev = 0;
    std::string key;
    view::Snapshot items;
};

struct ViewState {
    DocumentView doc;
    view::History history;
    // This document's elements, kept while it has not changed.
    struct {
        bool valid = false;
        uint64_t epoch = 0;
        const void* focus = nullptr;
        float vw = 0, vh = 0, sx = 0, sy = 0;
        uint64_t terminals = 0;  // DocumentView::terminalsSignature()
        std::string key;
        view::Snapshot items;
    } local;
    std::map<uint64_t, int> winNumbers;  // compositor window id -> N
    int nextWin = 1;
    std::map<uint64_t, AppCache> apps;   // by window id
    std::map<std::string, ControlServer::Handler> originals;
};

// What a view shows: whose elements, and a list page.
struct Scope {
    std::string key;
    std::set<int> windows;   // 0: this document
    int pageWindow = -1;
    uint32_t pageRoot = 0;
    int from = 0, count = 20;
};

using ViewDone = std::function<void(view::Snapshot snap, std::vector<WinInfo> wins, std::string error)>;
using Sink = std::function<void(bool, std::string)>;

// What an action does once its target is known: the commands to run.
using Plan = std::function<bool(const view::Item* target, const WinInfo* window,
                                std::vector<std::vector<std::string>>& steps, std::string& why)>;

// State, window enumeration & view assembly (control_view.cpp).
ViewState& stateOf(ControlServer& s);
bool aggregates(ControlServer& s);
std::vector<WinInfo> desktopWindows(ControlServer& s);
const WinInfo* findWin(const std::vector<WinInfo>& wins, int n);
std::string endpointForPid(uint32_t pid);
uint64_t parseRev(const std::string& s);
Scope defaultScope(const std::vector<WinInfo>& wins);
view::Snapshot filterTo(const view::Snapshot& snap, const Scope& sc);
void collectView(ControlServer& s, const Scope& sc, ViewDone done);

// Handle actions, inspection & capture (control_view_actions.cpp).
bool handleForm(const ControlCallPtr& call);
/// A second handle an action names (where a drag goes), with the point it is at once the view is taken.
struct Aim {
    std::string handle;
    float x = 0, y = 0;
};
void act(ControlServer& s, const ControlCallPtr& call, const std::string& target, Plan plan, double waitWindowMs = 0,
         std::shared_ptr<Aim> other = nullptr);
void cmdClickHandle(ControlServer& s, const ControlCallPtr& call);
/// Whether a drag names a handle at either end.
bool dragForm(const ControlCallPtr& call);
void cmdDragHandle(ControlServer& s, const ControlCallPtr& call);
void cmdTypeHandle(ControlServer& s, const ControlCallPtr& call, bool replace);
void cmdKeyHandle(ControlServer& s, const ControlCallPtr& call);
void cmdScroll(ControlServer& s, const ControlCallPtr& call);
void cmdFocus(ControlServer& s, const ControlCallPtr& call, bool close);
void cmdLaunch(ControlServer& s, const ControlCallPtr& call);
void cmdShot(ControlServer& s, const ControlCallPtr& call);
void cmdWhoHasKeys(ControlServer& s, const ControlCallPtr& call);
void cmdClipboard(ControlServer& s, const ControlCallPtr& call);

}  // namespace bro::engine::control_view
