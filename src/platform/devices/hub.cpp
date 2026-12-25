#include "platform/devices/backend.h"
#include "platform/devices/loopback.h"
#include "util/main_loop_wake.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <set>
#include <thread>

namespace bro::platform::devices {

namespace {

using What = Event::What;

// A program that has stopped taking events loses input rather than memory.
constexpr size_t kMostEvents = 100000;
// What a serial port holds for a program that is not reading, at the least.
constexpr size_t kSmallestBuffer = 256 * 1024;
// Devices come and go in bursts, and are usable a moment after they appear.
constexpr auto kSettle = std::chrono::milliseconds(300);

class Outbox {
public:
    void post(Event e) {
        bool first = false;
        {
            const std::lock_guard lock(mu_);
            if (e.what == What::Data && events_.size() >= kMostEvents) return;
            first = events_.empty();
            events_.push_back(std::move(e));
        }
        if (first) util::wakeMainLoop();
    }
    void reply(uint64_t client, uint32_t request, Reply r) {
        if (!request) return;
        Event e;
        e.client = client;
        e.target = request;
        e.reply = std::move(r);
        post(std::move(e));
    }
    void device(What what, uint64_t client, const DeviceInfo& d) {
        Event e;
        e.what = what;
        e.client = client;
        e.reply.text = deviceJson(d);
        post(std::move(e));
    }
    std::vector<Event> take() {
        const std::lock_guard lock(mu_);
        return std::exchange(events_, {});
    }

private:
    std::mutex mu_;
    std::vector<Event> events_;
};

std::vector<DeviceInfo> systemDevices(Kind kind) {
    switch (kind) {
        case Kind::Serial: return listSerial();
        case Kind::MidiIn: return listMidi(false);
        case Kind::MidiOut: return listMidi(true);
        case Kind::Bluetooth: return {};
        case Kind::Hid: break;
    }
    std::vector<DeviceInfo> found = listHid();
    for (DeviceInfo& d : found) withholdProtected(d.collections);
    std::erase_if(found, [](const DeviceInfo& d) { return d.collections.empty(); });
    return found;
}

// One open device and its thread.
class Connection final : public Sink {
public:
    using Opener = std::function<std::unique_ptr<Link>(Kind, const std::string& id, const OpenOptions&, const SinkPtr&,
                                                       HidReports&, Failure&)>;

    Connection(Outbox& out, uint64_t client, uint32_t number, Kind kind) : client(client), number(number), kind(kind), out_(out) {}

    // `self` keeps it whole until its thread has ended.
    static void start(const std::shared_ptr<Connection>& self, uint32_t request, std::string id, OpenOptions options,
                      Opener opener) {
        self->buffer_ = std::max(options.bufferSize, kSmallestBuffer);
        self->thread_ = std::thread([self, request, id = std::move(id), options, opener = std::move(opener)] {
            self->main(self, request, id, options, opener);
            self->finished_.store(true, std::memory_order_release);
            util::wakeMainLoop();
        });
    }
    bool finished() const { return finished_.load(std::memory_order_acquire); }
    const std::atomic<bool>& finishedFlag() const { return finished_; }
    void join() {
        if (thread_.joinable()) thread_.join();
    }
    // Its thread holds what it uses, and ends when the system lets go of it.
    void abandon() {
        if (thread_.joinable()) thread_.detach();
    }

    void enqueue(uint32_t request, Request what, double delayMs) {
        auto due = Clock::time_point::min();
        if (delayMs > 0)
            due = Clock::now() + std::chrono::duration_cast<Clock::duration>(
                                     std::chrono::duration<double, std::milli>(std::min(delayMs, 1e9)));
        {
            const std::lock_guard lock(mu_);
            queue_.emplace(due, Waiting{request, std::move(what)});
        }
        cv_.notify_all();
    }
    void want() {
        {
            const std::lock_guard lock(mu_);
            wanted_ = true;
            deliver();
        }
        cv_.notify_all();
    }
    void drop() {
        const std::lock_guard lock(mu_);
        failWaiting();
        if (running_ && link_) link_->cancel();
    }
    void close(uint32_t request) {
        {
            const std::lock_guard lock(mu_);
            closing_ = true;
            closeRequest_ = request;
            if (running_ && link_) link_->cancel();
        }
        cv_.notify_all();
    }

    bool data(Packet p, bool mayWait) override {
        if (kind == Kind::Hid && (p.a > 255 || !reports_.input.test(p.a))) return true;
        std::unique_lock lock(mu_);
        if (closing_) return false;
        if (kind != Kind::Serial) {
            Event e;
            e.what = What::Data;
            e.client = client;
            e.target = number;
            e.packet = std::move(p);
            out_.post(std::move(e));
            return true;
        }
        if (mayWait) cv_.wait(lock, [this] { return closing_ || received_.size() < buffer_; });
        if (closing_) return false;
        received_.insert(received_.end(), p.bytes.begin(), p.bytes.end());
        deliver();
        return true;
    }
    void trouble(Failure f) override { tell(What::Trouble, std::move(f)); }
    void lost(Failure f) override {
        if (!lost_.exchange(true)) tell(What::Lost, std::move(f));
    }

    const uint64_t client;
    const uint32_t number;
    const Kind kind;

private:
    struct Waiting {
        uint32_t request = 0;
        Request what;
    };

    void tell(What what, Failure f) {
        Event e;
        e.what = what;
        e.client = client;
        e.target = number;
        e.reply.failure = std::move(f);
        out_.post(std::move(e));
    }

    // Under mu_.
    void deliver() {
        if (!wanted_ || received_.empty()) return;
        wanted_ = false;
        Event e;
        e.what = What::Data;
        e.client = client;
        e.target = number;
        e.packet.bytes = std::exchange(received_, {});
        out_.post(std::move(e));
    }
    void failWaiting() {
        for (auto& [due, w] : queue_) out_.reply(client, w.request, failed("AbortError", "the operation was aborted"));
        queue_.clear();
    }

    Reply allowed(Link& link, const Request& r) {
        if (kind == Kind::Hid) {
            const std::bitset<256>& ids = r.op == Op::Output ? reports_.output : reports_.feature;
            if (r.a > 255 || !ids.test(r.a)) return failed("NotAllowedError", "the device has no such report");
        }
        if (r.op == Op::Discard && (r.a & 1)) {
            const std::lock_guard lock(mu_);
            received_.clear();
        }
        cv_.notify_all();
        return link.run(r);
    }

    void main(const std::shared_ptr<Connection>& self, uint32_t request, const std::string& id,
              const OpenOptions& options, const Opener& opener) {
        Failure why;
        std::unique_ptr<Link> link = opener(kind, id, options, self, reports_, why);
        {
            Reply opened;
            if (!link) opened.failure = why ? why : networkError("the device could not be opened");
            const std::lock_guard lock(mu_);
            link_ = link.get();
            if (closing_ && link) opened = failed("AbortError", "the device was closed as it opened");
            out_.reply(client, request, std::move(opened));
        }
        while (link) {
            Waiting next;
            {
                std::unique_lock lock(mu_);
                while (!closing_ && (queue_.empty() || queue_.begin()->first > Clock::now())) {
                    if (queue_.empty()) cv_.wait(lock);
                    else cv_.wait_until(lock, Clock::time_point(queue_.begin()->first));
                }
                if (closing_) break;
                next = std::move(queue_.begin()->second);
                queue_.erase(queue_.begin());
                running_ = true;
            }
            Reply reply = allowed(*link, next.what);
            {
                const std::lock_guard lock(mu_);
                running_ = false;
                link->resume();
            }
            out_.reply(client, next.request, std::move(reply));
        }
        std::unique_lock lock(mu_);
        // One that did not open answers what it is asked until it is closed.
        while (!closing_) {
            failWaiting();
            cv_.wait(lock);
        }
        failWaiting();
        link_ = nullptr;
        const uint32_t closeRequest = closeRequest_;
        lock.unlock();
        link.reset();
        out_.reply(client, closeRequest, {});
    }

    Outbox& out_;
    std::thread thread_;
    std::atomic<bool> finished_{false}, lost_{false};
    HidReports reports_;  // set before the link's first input
    size_t buffer_ = kSmallestBuffer;

    std::mutex mu_;  // what follows
    std::condition_variable cv_;
    std::multimap<Clock::time_point, Waiting> queue_;  // in order, among those due at once
    Link* link_ = nullptr;
    bool running_ = false, closing_ = false, wanted_ = false;
    uint32_t closeRequest_ = 0;
    Bytes received_;
};

}  // namespace

struct Hub::Impl {
    Outbox out;

    // ---- the Hub's own thread: listing, hot-plug, scans ---------------------
    std::mutex mu;
    std::condition_variable cv;
    std::deque<std::function<void()>> tasks;
    bool stopping = false, dirty = false;
    Clock::time_point settled;
    std::set<uint64_t> watchers[kKinds];
    std::thread thread;
    std::atomic<bool> ended{false};
    // Its thread's alone.
    std::map<std::string, DeviceInfo> known[kKinds];
    bool listed[kKinds] = {};
    std::unique_ptr<Watch> watch;
    std::map<uint64_t, std::unique_ptr<Scan>> scans;

    // ---- the main thread's --------------------------------------------------
    std::map<uint32_t, std::shared_ptr<Connection>> open;
    std::vector<std::shared_ptr<Connection>> ending;
    uint32_t lastNumber = 0;

    std::mutex loopbackMu;
    std::map<uint32_t, std::shared_ptr<Loopback>> loopbacks;

    void later(std::function<void()> task) {
        {
            const std::lock_guard lock(mu);
            tasks.push_back(std::move(task));
            if (!thread.joinable()) thread = std::thread([this] { loop(); });
        }
        cv.notify_all();
    }

    void loop() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock lock(mu);
                for (;;) {
                    if (stopping) break;
                    if (!tasks.empty()) {
                        task = std::move(tasks.front());
                        tasks.pop_front();
                        break;
                    }
                    if (dirty && Clock::now() >= settled) break;
                    if (dirty) cv.wait_until(lock, Clock::time_point(settled));
                    else cv.wait(lock);
                }
                if (stopping) break;
                if (!task) dirty = false;
            }
            if (task) task();
            else refresh();
        }
        scans.clear();
        watch.reset();
        ended.store(true, std::memory_order_release);
    }

    void changed() {
        {
            const std::lock_guard lock(mu);
            dirty = true;
            settled = Clock::now() + kSettle;
        }
        cv.notify_all();
    }

    static std::map<std::string, DeviceInfo> byId(Kind kind) {
        std::map<std::string, DeviceInfo> out;
        for (DeviceInfo& d : systemDevices(kind)) {
            std::string id = d.id;
            out.emplace(std::move(id), std::move(d));
        }
        return out;
    }

    void refresh() {
        for (size_t k = 0; k < kKinds; ++k) {
            std::set<uint64_t> clients;
            {
                const std::lock_guard lock(mu);
                clients = watchers[k];
            }
            if (!listed[k] || clients.empty()) continue;
            std::map<std::string, DeviceInfo> now = byId(static_cast<Kind>(k));
            for (const uint64_t client : clients) {
                for (const auto& [id, d] : known[k])
                    if (!now.count(id)) out.device(What::Removed, client, d);
                for (const auto& [id, d] : now)
                    if (!known[k].count(id)) out.device(What::Added, client, d);
            }
            known[k] = std::move(now);
        }
    }

    bool watching(uint64_t client, Kind kind) {
        const std::lock_guard lock(mu);
        return watchers[static_cast<size_t>(kind)].count(client) != 0;
    }

    // ---- loopbacks ------------------------------------------------------------

    std::shared_ptr<Loopback> loopback(uint64_t client, uint32_t number) {
        const std::lock_guard lock(loopbackMu);
        const auto at = loopbacks.find(number);
        return at != loopbacks.end() && at->second->client() == client ? at->second : nullptr;
    }

    std::vector<DeviceInfo> loopbackDevices(uint64_t client, Kind kind) {
        std::vector<DeviceInfo> found;
        const std::lock_guard lock(loopbackMu);
        for (const auto& [number, l] : loopbacks) {
            if (l->client() != client || !l->plugged()) continue;
            for (const DeviceInfo& d : l->devices())
                if (d.kind == kind && (kind != Kind::Hid || !d.collections.empty())) found.push_back(d);
        }
        return found;
    }

    void announce(What what, Loopback& l) {
        for (const DeviceInfo& d : l.devices()) {
            if (d.kind == Kind::Hid && d.collections.empty()) continue;
            if (watching(l.client(), d.kind)) out.device(what, l.client(), d);
        }
    }

    // On a connection's thread.
    std::unique_ptr<Link> openLink(uint64_t client, Kind kind, const std::string& id, const OpenOptions& options,
                                   const SinkPtr& sink, HidReports& reports, Failure& why) {
        for (const DeviceInfo& d : loopbackDevices(client, kind)) {
            if (d.id != id) continue;
            std::shared_ptr<Loopback> owner;
            {
                const std::lock_guard lock(loopbackMu);
                for (const auto& [number, l] : loopbacks)
                    for (const DeviceInfo& o : l->devices())
                        if (o.id == id) owner = l;
            }
            reports = hidReports(d.collections);
            if (owner) return owner->open(d, sink, why);
        }
        if (kind == Kind::Bluetooth) return openBluetooth(id, sink, why);
        for (const DeviceInfo& d : systemDevices(kind)) {
            if (d.id != id) continue;
            reports = hidReports(d.collections);
            if (kind == Kind::Serial) return openSerial(d, options, sink, why);
            if (kind == Kind::Hid) return openHid(d, sink, why);
            return openMidi(d, sink, why);
        }
        why = networkError("the device is not there");
        return nullptr;
    }

    std::shared_ptr<Connection> connection(uint64_t client, uint32_t number) {
        const auto at = open.find(number);
        return at != open.end() && at->second->client == client ? at->second : nullptr;
    }

    void close(uint32_t number, uint32_t request) {
        const auto at = open.find(number);
        if (at == open.end()) return;
        at->second->close(request);
        ending.push_back(std::move(at->second));
        open.erase(at);
    }
};

Hub::Hub() : impl_(std::make_unique<Impl>()) {}
Hub::~Hub() = default;

Hub& Hub::get() {
    static Hub* hub = new Hub();  // ended by shutdown(), never destroyed at exit
    return *hub;
}

void Hub::list(uint64_t client, uint32_t request, Kind kind) {
    impl_->later([i = impl_.get(), client, request, kind] {
        std::vector<DeviceInfo> found = i->loopbackDevices(client, kind);
        for (DeviceInfo& d : systemDevices(kind)) found.push_back(std::move(d));
        Reply r;
        r.text = devicesJson(found);
        i->out.reply(client, request, std::move(r));
    });
}

void Hub::bluetoothAvailable(uint64_t client, uint32_t request) {
    impl_->later([i = impl_.get(), client, request] {
        Reply r;
        r.number = !i->loopbackDevices(client, Kind::Bluetooth).empty() || bluetoothPresent() ? 1 : 0;
        i->out.reply(client, request, std::move(r));
    });
}

void Hub::startScan(uint64_t client, uint32_t request) {
    impl_->later([i = impl_.get(), client, request] {
        for (const DeviceInfo& d : i->loopbackDevices(client, Kind::Bluetooth)) i->out.device(What::Found, client, d);
        Reply r;
        i->scans[client] = scanBluetooth([i, client](DeviceInfo d) { i->out.device(What::Found, client, d); }, r.failure);
        i->out.reply(client, request, std::move(r));
    });
}

void Hub::stopScan(uint64_t client) {
    impl_->later([i = impl_.get(), client] { i->scans.erase(client); });
}

void Hub::watch(uint64_t client, Kind kind) {
    const size_t k = static_cast<size_t>(kind);
    {
        const std::lock_guard lock(impl_->mu);
        if (!impl_->watchers[k].insert(client).second) return;
    }
    if (kind == Kind::Bluetooth) return;
    impl_->later([i = impl_.get(), k] {
        if (!i->watch) i->watch = watchDevices([i] { i->changed(); });
        if (i->listed[k]) return;
        i->listed[k] = true;
        i->known[k] = Impl::byId(static_cast<Kind>(k));
    });
}

uint32_t Hub::open(uint64_t client, uint32_t request, Kind kind, const std::string& id, const OpenOptions& options) {
    const uint32_t number = ++impl_->lastNumber;
    auto c = std::make_shared<Connection>(impl_->out, client, number, kind);
    impl_->open[number] = c;
    Connection::start(c, request, id, options,
                      [i = impl_.get(), client](Kind k, const std::string& device, const OpenOptions& o,
                                                const SinkPtr& sink, HidReports& reports, Failure& why) {
                          return i->openLink(client, k, device, o, sink, reports, why);
                      });
    return number;
}

void Hub::run(uint64_t client, uint32_t number, uint32_t request, Request what, double delayMs) {
    if (const auto c = impl_->connection(client, number)) c->enqueue(request, std::move(what), delayMs);
    else impl_->out.reply(client, request, failed("NetworkError", "the device is not open"));
}

void Hub::want(uint64_t client, uint32_t number) {
    if (const auto c = impl_->connection(client, number)) c->want();
}

void Hub::drop(uint64_t client, uint32_t number) {
    if (const auto c = impl_->connection(client, number)) c->drop();
}

void Hub::close(uint64_t client, uint32_t number, uint32_t request) {
    if (impl_->connection(client, number)) impl_->close(number, request);
    else impl_->out.reply(client, request, {});
}

uint32_t Hub::makeLoopback(uint64_t client, LoopbackSetup setup, std::vector<std::string>& ids) {
    const uint32_t number = ++impl_->lastNumber;
    auto l = std::make_shared<Loopback>(number, client, std::move(setup),
                                        [out = &impl_->out, client, number](const char* what, Packet p) {
                                            Event e;
                                            e.what = What::Loopback;
                                            e.client = client;
                                            e.target = number;
                                            e.reply.text = what;
                                            e.packet = std::move(p);
                                            out->post(std::move(e));
                                        });
    for (const DeviceInfo& d : l->devices()) ids.push_back(d.id);
    {
        const std::lock_guard lock(impl_->loopbackMu);
        impl_->loopbacks[number] = l;
    }
    impl_->announce(What::Added, *l);
    return number;
}

bool Hub::loopbackSend(uint64_t client, uint32_t number, uint32_t a, Bytes bytes) {
    const auto l = impl_->loopback(client, number);
    return l && l->send(a, bytes);
}

void Hub::loopbackSignals(uint64_t client, uint32_t number, uint32_t signals) {
    if (const auto l = impl_->loopback(client, number)) l->setSignals(signals);
}

void Hub::loopbackPlug(uint64_t client, uint32_t number, bool in) {
    const auto l = impl_->loopback(client, number);
    if (!l || l->plugged() == in) return;
    l->plug(in);
    impl_->announce(in ? What::Added : What::Removed, *l);
}

void Hub::loopbackRemove(uint64_t client, uint32_t number) {
    loopbackPlug(client, number, false);
    if (!impl_->loopback(client, number)) return;
    const std::lock_guard lock(impl_->loopbackMu);
    impl_->loopbacks.erase(number);
}

std::vector<uint64_t> Hub::clientsWith(Kind kind) {
    std::vector<uint64_t> out;
    for (const auto& [number, c] : impl_->open)
        if (c->kind == kind && std::find(out.begin(), out.end(), c->client) == out.end()) out.push_back(c->client);
    return out;
}

void Hub::revoke(uint64_t client, Kind kind, const Failure& why) {
    std::vector<uint32_t> numbers;
    for (const auto& [number, c] : impl_->open)
        if (c->client == client && c->kind == kind) numbers.push_back(number);
    for (const uint32_t number : numbers) {
        impl_->open[number]->lost(why);
        impl_->close(number, 0);
    }
}

void Hub::dropClient(uint64_t client) {
    std::vector<uint32_t> numbers;
    for (const auto& [number, c] : impl_->open)
        if (c->client == client) numbers.push_back(number);
    for (const uint32_t number : numbers) impl_->close(number, 0);
    {
        const std::lock_guard lock(impl_->loopbackMu);
        std::erase_if(impl_->loopbacks, [client](const auto& l) { return l.second->client() == client; });
    }
    bool scans = false;
    {
        const std::lock_guard lock(impl_->mu);
        for (auto& w : impl_->watchers) w.erase(client);
        scans = impl_->thread.joinable();
    }
    if (scans) stopScan(client);
}

std::vector<Event> Hub::take() {
    std::erase_if(impl_->ending, [](const std::shared_ptr<Connection>& c) {
        if (!c->finished()) return false;
        c->join();
        return true;
    });
    return impl_->out.take();
}

void Hub::shutdown() {
    // A system call that connects cannot be cut short everywhere, and the
    // program does not wait for one to leave.
    const auto end = Clock::now() + std::chrono::seconds(3);
    const auto inTime = [end](const std::atomic<bool>& done) {
        while (!done.load(std::memory_order_acquire) && Clock::now() < end)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return done.load(std::memory_order_acquire);
    };
    while (!impl_->open.empty()) impl_->close(impl_->open.begin()->first, 0);
    for (const auto& c : impl_->ending) inTime(c->finishedFlag()) ? c->join() : c->abandon();
    impl_->ending.clear();
    {
        const std::lock_guard lock(impl_->mu);
        impl_->stopping = true;
        impl_->tasks.clear();
        for (auto& w : impl_->watchers) w.clear();
    }
    impl_->cv.notify_all();
    if (impl_->thread.joinable()) {
        if (!inTime(impl_->ended)) {
            impl_->thread.detach();  // and what it holds stays
            return;
        }
        impl_->thread.join();
    }
    impl_->ended = false;
    impl_->stopping = impl_->dirty = false;
    for (size_t k = 0; k < kKinds; ++k) {
        impl_->listed[k] = false;
        impl_->known[k].clear();
    }
    {
        const std::lock_guard lock(impl_->loopbackMu);
        impl_->loopbacks.clear();
    }
    (void)impl_->out.take();
}

}  // namespace bro::platform::devices
