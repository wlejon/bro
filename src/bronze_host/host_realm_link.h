#pragma once

// Reaching a realm from another thread: what the web APIs whose parts live on
// several threads (message ports, SharedWorker, service workers, locks) are
// built on.
//
//   Mailbox     a JS thread's queue of tasks, posted from any thread, run by
//               the thread's own loop (hostFrame on the page's thread, the
//               worker loop on a worker's).
//   RealmLink   one realm: its thread's mailbox, and on the page's thread
//               which compartment, and of which page (a reload makes a new
//               one, and what was meant for the old page is dropped).
//   realm hooks the one JS function each of bro's own modules leaves for C++
//               to call it with (`native.on(fn)` in js/), by module name.
//   WebOrigin   whose storage, locks and shared workers the running code
//               shares: the app's, or an appview's own.

#include "bronze_host/host_builder.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>

namespace bro::bronze_host {

class Mailbox {
public:
    using Task = std::function<void()>;

    // Any thread. Dropped once the mailbox has closed.
    void post(Task task);
    // The thread that runs the tasks, and what ends its wait.
    void adopt(std::function<void()> wake);
    // Runs what is queued, a microtask checkpoint after each task. Answers
    // whether there was anything.
    bool drain();
    void close();

private:
    std::mutex mu_;
    std::deque<Task> tasks_;
    std::function<void()> wake_;
    bool closed_ = false;
};

// The calling thread's mailbox, made on first use.
std::shared_ptr<Mailbox> threadMailbox();
// A worker's, made before its thread was started: the calling thread runs it
// from now on.
void adoptThreadMailbox(std::shared_ptr<Mailbox> box);
void closeThreadMailbox();
bool drainThreadMailbox();

struct RealmLink {
    std::shared_ptr<Mailbox> box;
    bool page = false;           // the page's thread, where `compartment` counts
    uint64_t compartment = 0;
    uint64_t epoch = 0;

    bool sameRealm(const RealmLink& o) const {
        return box == o.box && page == o.page && compartment == o.compartment && epoch == o.epoch;
    }
};

RealmLink currentRealmLink();
// Another document's. The page's thread.
RealmLink realmLinkOfCompartment(uint64_t compartment);
// Runs `body` in the realm, on its thread, unless the realm is gone by then.
// `body` may be destroyed on another thread: it holds no JS value.
void postToRealm(const RealmLink& link, std::function<void()> body);
// The calling thread's posts are dropped while `cutOff` is set: a Worker's
// that was terminated in a native call, whose script goes on for a moment
// when that comes back. Null: none are.
void setThreadCutOff(const std::atomic<bool>* cutOff);
// Has the IndexedDB installed next, in the current realm, hear of the others'
// changes at once.
void wakeNextIndexedDB();

// The function js/ module `name` handles C++'s calls with, in the current
// realm; callRealmHook calls it and reports what it throws. False when the
// module has not left one.
void setRealmHook(const std::string& name, Value fn);
bool hasRealmHook(const std::string& name);
bool callRealmHook(const std::string& name, std::span<const Value> args);
// Drops the realm's hooks: a compartment's teardown, a worker thread's end.
void dropRealmHooks(uint64_t compartment);

struct WebOrigin {
    std::string appDir;   // the folder bro://app/ (or the appview) is
    std::string folder;   // where its storage goes

    const std::string& key() const { return folder; }
};
WebOrigin currentWebOrigin();
// A worker's: its maker's.
void setThreadWebOrigin(WebOrigin origin);

// What a realm shares with others ends with it: ports, locks held or waited
// for, shared workers owned, its service worker client. Called in the realm.
void endRealmSharing();
// The same for the app's page as it goes in a reload. Its realm stays, so
// each module there is told ("reset"), and what is still queued for the page
// does not run.
void endPageSharing();

}  // namespace bro::bronze_host
