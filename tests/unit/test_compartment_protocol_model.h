#pragma once

// Exhaustive deterministic state-space model checker for bro's <appview>
// compartment lifecycle, nested CompartmentScope stack, fiber execution,
// deferred teardown / reapDeadCompartments, promise job context capture,
// and AppPermissions resolver isolation (src/bronze_host/host_compartment.cpp).

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::compartment_model {

struct CompartmentFaults {
    // Reproduces real bug #1: deadSlot() points to host processPermissions()!
    bool dead_slot_uses_host_perms = false;
    // Reproduces real bug #2: resolvePermissions() returns c->permissions while c->dying!
    bool dying_compartment_retains_grants = false;
    // Destroys realm eagerly while compartment is still in use (on scope stack or fiber)!
    bool eager_destroy_while_in_use = false;
    // Destroying <appview> fails to cascade teardown to its child <iframe>!
    bool skip_child_cascade_teardown = false;
    // Nested CompartmentScope unwind fails to restore outer compartment's realm!
    bool nested_scope_pop_mismatch = false;
};

// Compartments:
//   0: Host App (grants: HostPerms = 0b11, always Live)
//   1: Embedded <appview> (grants: AppViewPerms = 0b01, separate fiber)
//   2: Child <iframe> hosted inside <appview> (inherits AppViewPerms = 0b01)
enum CompId : uint8_t {
    COMP_HOST = 0,
    COMP_APPVIEW = 1,
    COMP_CHILD_IFRAME = 2,
    COMP_COUNT = 3,
};

enum class CompLife : uint8_t {
    Absent = 0,
    Live = 1,
    DyingDeferred = 2,  // marked dying, deferred in `dead` while inUse
    Destroyed = 3,      // realm destroyed & removed from `byRealm`; doc in `deadDocuments`
};

// Effective permission mask resolved for a compartment or document lookup:
//   0b00 = DeniedPerms (locked-down stopped/dying permissions)
//   0b01 = AppViewPerms (limited embedded app grants)
//   0b11 = HostPerms (host process full grants)
constexpr uint8_t kPermDenied = 0b00;
constexpr uint8_t kPermAppView = 0b01;
constexpr uint8_t kPermHost = 0b11;

struct CompartmentState {
    std::array<CompLife, COMP_COUNT> life = {CompLife::Live, CompLife::Absent, CompLife::Absent};
    // Active realm stack (top = currentRealm; bottom is always COMP_HOST).
    uint8_t stackLen = 1;
    std::array<uint8_t, 4> stack = {COMP_HOST, 0, 0, 0};
    // Whether <appview> fiber currently has an active frame (`fiberDepth > 0`).
    bool appviewFiberActive = false;
    // Captured promise job context: 0 = none, 1..3 = compId + 1
    uint8_t pendingJobCtx = 0;
    // Whether <appview>'s document is recorded in `deadDocuments`
    bool appviewDocDead = false;
    // Use-after-free detector: set if a destroyed realm was entered or freed while on stack
    bool realmUseAfterFree = false;

    bool operator==(const CompartmentState& o) const noexcept = default;
};

struct CompartmentStateHash {
    size_t operator()(const CompartmentState& s) const noexcept {
        uint64_t h = 14695981039346656037ULL;
        auto mix = [&](uint64_t x) {
            h ^= x;
            h *= 1099511628211ULL;
        };
        for (auto l : s.life) mix(static_cast<uint8_t>(l));
        mix(s.stackLen);
        for (uint8_t i = 0; i < s.stackLen; ++i) mix(s.stack[i]);
        mix(s.appviewFiberActive ? 1u : 0u);
        mix(s.pendingJobCtx);
        mix(s.appviewDocDead ? 1u : 0u);
        mix(s.realmUseAfterFree ? 1u : 0u);
        return static_cast<size_t>(h);
    }
};

struct CompartmentModelResult {
    bool safe = true;
    size_t statesVisited = 0;
    size_t transitionsVisited = 0;
    size_t cleanTeardownStates = 0;
    std::string violation;
    std::vector<std::string> trace;
};

inline bool compartmentInUse(const CompartmentState& s, uint8_t id) noexcept {
    if (id == COMP_APPVIEW && s.appviewFiberActive) return true;
    for (uint8_t i = 0; i < s.stackLen; ++i) {
        if (s.stack[i] == id) return true;
    }
    return false;
}

inline uint8_t resolveCurrentPerms(const CompartmentState& s, const CompartmentFaults& f) noexcept {
    const uint8_t cur = s.stack[s.stackLen - 1];
    if (cur == COMP_HOST) return kPermHost;
    if (s.life[cur] == CompLife::DyingDeferred) {
        return f.dying_compartment_retains_grants ? kPermAppView : kPermDenied;
    }
    if (s.life[cur] == CompLife::Destroyed) return kPermDenied;
    return kPermAppView;
}

inline uint8_t resolveDocPerms(const CompartmentState& s, uint8_t docCompId, const CompartmentFaults& f) noexcept {
    if (docCompId == COMP_HOST) return kPermHost;
    if (s.life[docCompId] == CompLife::Live) return kPermAppView;
    if (docCompId == COMP_APPVIEW && s.appviewDocDead) {
        // Mirrors compartmentForDocument(doc) -> &deadSlot()
        return f.dead_slot_uses_host_perms ? kPermHost : kPermDenied;
    }
    return kPermDenied;
}

inline bool checkCompartmentInvariants(const CompartmentState& s,
                                       const CompartmentFaults& f,
                                       std::string& err) {
    // Inv 1: No realm use-after-free (never destroy realm while on stack or fiber active).
    if (s.realmUseAfterFree) {
        err = "realm destroyed or entered while in use (use-after-free)";
        return false;
    }
    for (uint8_t i = 0; i < s.stackLen; ++i) {
        if (s.life[s.stack[i]] == CompLife::Destroyed) {
            err = "destroyed compartment remains on entered realm stack";
            return false;
        }
    }

    // Inv 2: Child <iframe> cannot remain Live after its parent <appview> is Dying/Destroyed!
    if ((s.life[COMP_APPVIEW] == CompLife::DyingDeferred || s.life[COMP_APPVIEW] == CompLife::Destroyed) &&
        s.life[COMP_CHILD_IFRAME] == CompLife::Live) {
        err = "child iframe remained Live after parent <appview> teardown";
        return false;
    }

    // Inv 3: Current permission resolver MUST match active compartment & NEVER elevate!
    const uint8_t cur = s.stack[s.stackLen - 1];
    const uint8_t curPerms = resolveCurrentPerms(s, f);
    if (cur == COMP_HOST) {
        if (curPerms != kPermHost) {
            err = "host compartment lost host permissions";
            return false;
        }
    } else if (s.life[cur] == CompLife::Live) {
        if (curPerms != kPermAppView) {
            err = "live child compartment received wrong permissions (privilege leak)";
            return false;
        }
    } else {
        // Dying or stopped compartment MUST have kPermDenied (0)!
        if (curPerms != kPermDenied) {
            err = "dying/stopped compartment retained non-zero permissions";
            return false;
        }
    }

    // Inv 4: Stopped document lookup (`deadSlot()`) MUST NEVER return HostPerms!
    if (s.appviewDocDead) {
        const uint8_t deadDocPerms = resolveDocPerms(s, COMP_APPVIEW, f);
        if (deadDocPerms != kPermDenied) {
            err = "stopped <appview> document resolved to non-denied permissions (host privilege leak!)";
            return false;
        }
    }

    // Inv 5: Whenever <appview>'s fiber is active, COMP_APPVIEW MUST remain on the entered stack!
    if (s.appviewFiberActive) {
        bool found = false;
        for (uint8_t i = 0; i < s.stackLen; ++i) {
            if (s.stack[i] == COMP_APPVIEW) { found = true; break; }
        }
        if (!found) {
            err = "active <appview> fiber lost its compartment on the entered realm stack (scope pop mismatch!)";
            return false;
        }
    }

    return true;
}

inline CompartmentModelResult exploreCompartmentProtocolModel(const CompartmentFaults& faults) {
    CompartmentModelResult res;
    std::unordered_map<CompartmentState, size_t, CompartmentStateHash> visited;
    struct Node {
        CompartmentState st;
        int parent = -1;
        std::string action;
    };
    std::vector<Node> nodes;
    std::deque<size_t> q;

    auto enqueue = [&](const CompartmentState& next, int parent, std::string action) -> bool {
        ++res.transitionsVisited;
        std::string err;
        if (!checkCompartmentInvariants(next, faults, err)) {
            res.safe = false;
            res.violation = std::move(err);
            std::vector<std::string> rev;
            rev.push_back(std::move(action));
            for (int p = parent; p >= 0; p = nodes[static_cast<size_t>(p)].parent) {
                if (!nodes[static_cast<size_t>(p)].action.empty()) {
                    rev.push_back(nodes[static_cast<size_t>(p)].action);
                }
            }
            std::reverse(rev.begin(), rev.end());
            res.trace = std::move(rev);
            return false;
        }
        if (visited.find(next) == visited.end()) {
            const size_t id = nodes.size();
            visited.emplace(next, id);
            nodes.push_back(Node{next, parent, std::move(action)});
            q.push_back(id);
            ++res.statesVisited;
            if (next.life[COMP_APPVIEW] == CompLife::Destroyed &&
                next.life[COMP_CHILD_IFRAME] != CompLife::Live &&
                next.stackLen == 1 && !next.appviewFiberActive) {
                ++res.cleanTeardownStates;
            }
        }
        return true;
    };

    CompartmentState init;
    visited.emplace(init, 0);
    nodes.push_back(Node{init, -1, "init(host)"});
    q.push_back(0);
    res.statesVisited = 1;

    while (!q.empty()) {
        const size_t cid = q.front();
        q.pop_front();
        const CompartmentState s = nodes[cid].st;
        const uint8_t cur = s.stack[s.stackLen - 1];

        // 1) Create <appview> from Host
        if (s.life[COMP_APPVIEW] == CompLife::Absent) {
            CompartmentState n = s;
            n.life[COMP_APPVIEW] = CompLife::Live;
            if (!enqueue(n, static_cast<int>(cid), "create_appview")) return res;
        }

        // 2) Create child <iframe> inside live <appview>
        if (s.life[COMP_APPVIEW] == CompLife::Live && s.life[COMP_CHILD_IFRAME] == CompLife::Absent) {
            CompartmentState n = s;
            n.life[COMP_CHILD_IFRAME] = CompLife::Live;
            if (!enqueue(n, static_cast<int>(cid), "create_child_iframe")) return res;
        }

        // 3) Nested CompartmentScope enter into any Live compartment (depth <= 4)
        if (s.stackLen < 4) {
            for (uint8_t target = 0; target < COMP_COUNT; ++target) {
                if (target == cur || s.life[target] != CompLife::Live) continue;
                CompartmentState n = s;
                n.stack[n.stackLen++] = target;
                if (!enqueue(n, static_cast<int>(cid),
                             "enter_scope(comp=" + std::to_string(target) + ")")) {
                    return res;
                }
            }
        }

        // 4) Unwind CompartmentScope (pop top of stack, excluding the fiber's own root entry
        //    which is popped only by fiber_yield_or_done)
        if (s.stackLen > 1) {
            uint8_t appviewCount = 0;
            for (uint8_t i = 0; i < s.stackLen; ++i) {
                if (s.stack[i] == COMP_APPVIEW) ++appviewCount;
            }
            const bool isFiberRoot = s.appviewFiberActive && cur == COMP_APPVIEW && appviewCount == 1;
            if (!isFiberRoot) {
                CompartmentState n = s;
                if (faults.nested_scope_pop_mismatch && n.stackLen >= 2 && cur == COMP_HOST) {
                    // Bug: pop leaves Host on top instead of restoring outer <appview> scope!
                    n.stack[n.stackLen - 2] = COMP_HOST;
                }
                --n.stackLen;
                if (!enqueue(n, static_cast<int>(cid), "exit_scope")) return res;
            }
        }

        // 5) Start / Finish <appview> fiber execution slice (onFiber)
        if (s.life[COMP_APPVIEW] == CompLife::Live && !s.appviewFiberActive && s.stackLen < 4 &&
            cur != COMP_APPVIEW) {
            CompartmentState n = s;
            n.appviewFiberActive = true;
            n.stack[n.stackLen++] = COMP_APPVIEW;
            if (!enqueue(n, static_cast<int>(cid), "fiber_begin(appview)")) return res;
        }
        if (s.appviewFiberActive && s.stackLen > 1 && cur == COMP_APPVIEW) {
            CompartmentState n = s;
            n.appviewFiberActive = false;
            --n.stackLen;
            if (!enqueue(n, static_cast<int>(cid), "fiber_yield_or_done(appview)")) return res;
        }

        // 6) Capture & run promise job context (`captureJobContext` / `enterJobContext`)
        if (s.pendingJobCtx == 0 && cur != COMP_HOST && s.life[cur] == CompLife::Live) {
            CompartmentState n = s;
            n.pendingJobCtx = static_cast<uint8_t>(cur + 1);
            if (!enqueue(n, static_cast<int>(cid), "capture_promise_job")) return res;
        }
        if (s.pendingJobCtx != 0 && s.stackLen < 4) {
            const uint8_t target = static_cast<uint8_t>(s.pendingJobCtx - 1);
            CompartmentState n = s;
            n.pendingJobCtx = 0;
            // Only enter if target is still Live (not dying/destroyed!)
            if (s.life[target] == CompLife::Live && cur != target) {
                n.stack[n.stackLen++] = target;
            }
            if (!enqueue(n, static_cast<int>(cid), "run_promise_job")) return res;
        }

        // 7) Destroy <appview> (and cascade teardown to child <iframe>)
        if (s.life[COMP_APPVIEW] == CompLife::Live) {
            CompartmentState n = s;
            n.appviewDocDead = true;
            auto tear = [&](uint8_t id) {
                if (n.life[id] != CompLife::Live) return;
                if (compartmentInUse(n, id)) {
                    if (faults.eager_destroy_while_in_use) {
                        n.life[id] = CompLife::Destroyed;
                        n.realmUseAfterFree = true;
                    } else {
                        n.life[id] = CompLife::DyingDeferred;
                    }
                } else {
                    n.life[id] = CompLife::Destroyed;
                }
            };
            tear(COMP_APPVIEW);
            if (!faults.skip_child_cascade_teardown) {
                tear(COMP_CHILD_IFRAME);
            }
            if (!enqueue(n, static_cast<int>(cid), "destroy_appview")) return res;
        }

        // 8) Reap deferred dead compartments (`reapDeadCompartments`)
        bool anyDeferred = false;
        for (uint8_t id = 1; id < COMP_COUNT; ++id) {
            if (s.life[id] == CompLife::DyingDeferred && !compartmentInUse(s, id)) {
                anyDeferred = true;
            }
        }
        if (anyDeferred) {
            CompartmentState n = s;
            for (uint8_t id = 1; id < COMP_COUNT; ++id) {
                if (n.life[id] == CompLife::DyingDeferred && !compartmentInUse(n, id)) {
                    n.life[id] = CompLife::Destroyed;
                }
            }
            if (!enqueue(n, static_cast<int>(cid), "reap_dead_compartments")) return res;
        }
    }

    return res;
}

}  // namespace bro::compartment_model
