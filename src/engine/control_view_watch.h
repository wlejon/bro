#pragma once

// Long-poll view watch ticker helper for `view --since=rN --wait=<secs>`
// (engine/control_view.cpp). Holds a ControlCallPtr across frames without
// blocking the engine thread and replies immediately when a non-excluded
// revision commits or when the wait window elapses.

#include "engine/agent_view.h"
#include "engine/control.h"

#include <functional>
#include <memory>
#include <string>

namespace bro::engine::view_watch {

struct WatchSpec {
    std::string scopeKey;
    uint64_t since = 0;
    bool rects = false;
    bool json = false;
    std::string excludeActor;
    double deadlineMs = 0.0;
};

template <typename CollectFn, typename CommitFn, typename HistoryFn>
void startLongPoll(ControlServer& server, ControlCallPtr call, WatchSpec spec,
                   CollectFn collect, CommitFn commitSnap, HistoryFn getHistory) {
    struct State {
        bool inFlight = false;
        double nextPollMs = 0.0;
    };
    auto st = std::make_shared<State>();
    ControlServer* srv = &server;

    auto formatReply = [json = spec.json, key = spec.scopeKey, since = spec.since, rects = spec.rects,
                        excl = spec.excludeActor](const view::History& h) -> std::string {
        return json ? view::formatJsonReply(h, key, since, rects, excl)
                    : h.reply(key, since, rects, excl);
    };

    server.addTicker([srv, call, spec, st, collect = std::move(collect), commitSnap = std::move(commitSnap),
                      getHistory = std::move(getHistory), formatReply]() mutable -> bool {
        if (call->done()) return true;
        const double now = srv->clockMs();
        const bool expired = now >= spec.deadlineMs;
        if (st->inFlight) return false;
        if (!expired && now < st->nextPollMs) return false;

        st->inFlight = true;
        st->nextPollMs = now + 20.0;
        collect([srv, call, spec, st, expired, &commitSnap, &getHistory, formatReply](view::Snapshot snap,
                                                                                       std::string err) {
            st->inFlight = false;
            if (call->done()) return;
            if (!err.empty()) return call->fail(std::move(err));
            const uint64_t rev = commitSnap(std::move(snap));
            const view::History& h = getHistory();
            const bool unchanged = (spec.since > 0) &&
                (rev == spec.since || h.onlyActorSince(spec.scopeKey, spec.since, spec.excludeActor));
            if (!unchanged || expired || srv->clockMs() >= spec.deadlineMs) {
                call->ok(formatReply(h));
            }
        });
        return false;
    });
}

}  // namespace bro::engine::view_watch
