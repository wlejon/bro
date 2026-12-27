#pragma once

// The listeners of a Worker object, or of a worker's own global: what
// addEventListener was given (functions and handleEvent objects, with
// `capture`, `once` and `signal`), and the dispatch over them and the on*
// attribute. Used on the thread that made it. See docs/worker-api.js.

#include "bronze_host/host_values.h"
#include "embed/embed.h"
#include "embed/embed_events.h"

#include <algorithm>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bro::bronze_host {

class WorkerListeners {
public:
    void add(std::span<const Value> a) {
        if (a.size() < 2 || !named(a[0]) || !isListener(a[1])) return;
        auto l = std::make_shared<Listener>();
        l->type = ev::toUtf8(a[0]);
        l->fn.set(a[1]);
        if (a.size() > 2) {
            l->capture = captureOf(a[2]);
            if (ev::isObject(a[2])) {
                l->once = ev::toBool(ev::getProperty(a[2], "once"));
                l->signal.set(ev::getProperty(a[2], "signal"));
            }
        }
        if (aborted(*l)) return;
        prune();
        if (find(l->type, a[1], l->capture) == list_.end()) list_.push_back(std::move(l));
    }

    void remove(std::span<const Value> a) {
        if (a.size() < 2 || !named(a[0]) || !isListener(a[1])) return;
        const auto it = find(ev::toUtf8(a[0]), a[1], a.size() > 2 && captureOf(a[2]));
        if (it == list_.end()) return;
        (*it)->removed = true;
        list_.erase(it);
    }

    // Whether anybody is told of an event of `type` besides the on* attribute.
    bool listening(std::string_view type) const {
        return std::any_of(list_.begin(), list_.end(), [&](const auto& l) { return l->type == type && !l->removed; });
    }

    void clear() {
        for (auto& l : list_) l->removed = true;
        list_.clear();
    }

    // Runs `handler` (the on* attribute's value, or anything else for none),
    // then the listeners of `type`, with `self` as target. `scopeError`: the
    // handler is a worker global's onerror, called with the message, the file,
    // the line, the column and the error, and cancelling by answering true.
    // What one of them throws goes to `report(Value)`. Answers whether the
    // event was cancelled.
    template <class Report>
    bool dispatch(Value selfIn, Value eventIn, const std::string& type, Value handlerIn, bool scopeError,
                  Report&& report) {
        const ev::Persistent self(selfIn), event(eventIn), handler(handlerIn);
        const bool real = ev::isEvent(event.get());
        if (real) {
            ev::setEventFlags(event.get(), ev::EventFlag::Dispatching, true);
            ev::setEventStep(event.get(), self.get(), self.get(), kAtTarget);
        }

        const std::vector<std::shared_ptr<Listener>> snapshot = list_;
        if (ev::isFunction(handler.get())) {
            const ev::CallResult r = scopeError ? callScopeError(self, event, handler) : callWith(handler, self, event);
            if (r.thrown) report(r.value);
            else if (real && ev::isBool(r.value) && ev::toBool(r.value) == scopeError)
                ev::setEventFlags(event.get(), ev::EventFlag::Canceled, cancelable(event) || canceled(event));
        }
        for (const auto& l : snapshot) {
            if (real && (ev::eventFlags(event.get()) & ev::EventFlag::StoppedNow)) break;
            if (l->type != type || l->removed || aborted(*l)) continue;
            if (l->once) {
                l->removed = true;
                std::erase(list_, l);
            }
            ev::CallResult r;
            if (ev::isFunction(l->fn.get())) {
                r = callWith(l->fn, self, event);
            } else {
                const ev::Persistent method(ev::getProperty(l->fn.get(), "handleEvent"));
                if (!ev::isFunction(method.get())) continue;
                r = callWith(method, l->fn, event);
            }
            if (r.thrown) report(r.value);
        }

        if (!real) return false;
        ev::setEventStep(event.get(), self.get(), ev::null(), 0);
        ev::setEventFlags(event.get(),
                          ev::EventFlag::Dispatching | ev::EventFlag::Stopped | ev::EventFlag::StoppedNow, false);
        return canceled(event);
    }

    // The script's own dispatchEvent(event). `handlerOf(type)` is the on*
    // attribute's value; `scopeError` as above, for an ErrorEvent called
    // 'error'.
    template <class HandlerOf, class Report>
    Value dispatchEvent(Value self, std::span<const Value> a, bool scope, HandlerOf&& handlerOf, Report&& report) {
        if (a.empty() || !ev::isEvent(a[0]))
            return ev::throwTypeError("Failed to execute 'dispatchEvent' on 'EventTarget': parameter 1 is not of type 'Event'.");
        if (ev::eventFlags(a[0]) & (ev::EventFlag::Dispatching | ev::EventFlag::Uninitialized))
            return ev::throwValue(hostMakeDomError("InvalidStateError", "The event is already being dispatched."));
        const std::string type = ev::eventType(a[0]);
        ev::setEventFlags(a[0], ev::EventFlag::Trusted, false);
        const bool scopeError = scope && type == "error" && !ev::isUndefined(ev::getProperty(a[0], "lineno"));
        return ev::fromBool(!dispatch(self, a[0], type, handlerOf(type), scopeError, report));
    }

private:
    static constexpr int kAtTarget = 2;

    struct Listener {
        std::string type;
        ev::Persistent fn;
        ev::Persistent signal;
        bool capture = false;
        bool once = false;
        bool removed = false;
    };

    static bool named(Value type) { return !ev::isObject(type) && !ev::isSymbol(type) && !ev::isFunction(type); }
    static bool isListener(Value v) { return ev::isFunction(v) || ev::isObject(v); }
    static bool captureOf(Value options) {
        return ev::toBool(ev::isObject(options) ? ev::getProperty(options, "capture") : options);
    }
    static bool aborted(const Listener& l) {
        return ev::isObject(l.signal.get()) && ev::toBool(ev::getProperty(l.signal.get(), "aborted"));
    }
    static bool cancelable(const ev::Persistent& e) { return ev::eventFlags(e.get()) & ev::EventFlag::Cancelable; }
    static bool canceled(const ev::Persistent& e) { return ev::eventFlags(e.get()) & ev::EventFlag::Canceled; }

    static ev::CallResult callWith(const ev::Persistent& fn, const ev::Persistent& self, const ev::Persistent& event) {
        const Value arg = event.get();
        return ev::call(fn.get(), self.get(), std::span<const Value>(&arg, 1));
    }

    static ev::CallResult callScopeError(const ev::Persistent& self, const ev::Persistent& event,
                                         const ev::Persistent& fn) {
        const Value args[5] = {ev::getProperty(event.get(), "message"), ev::getProperty(event.get(), "filename"),
                               ev::getProperty(event.get(), "lineno"), ev::getProperty(event.get(), "colno"),
                               ev::getProperty(event.get(), "error")};
        return ev::call(fn.get(), self.get(), std::span<const Value>(args, 5));
    }

    std::vector<std::shared_ptr<Listener>>::iterator find(const std::string& type, Value fn, bool capture) {
        return std::find_if(list_.begin(), list_.end(), [&](const std::shared_ptr<Listener>& l) {
            return l->type == type && l->capture == capture && ev::toBits(l->fn.get()) == ev::toBits(fn);
        });
    }

    void prune() {
        std::erase_if(list_, [](const std::shared_ptr<Listener>& l) { return aborted(*l); });
    }

    std::vector<std::shared_ptr<Listener>> list_;
};

}  // namespace bro::bronze_host
