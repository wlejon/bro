#pragma once

// The DevTools endpoint's transport (docs/devtools-protocol.md): one TCP
// listener on 127.0.0.1, its small HTTP side (/json/version, /json/list) and
// its WebSockets, all on a thread of their own. What clients send is queued
// for the page thread, which take()s it between frames; send() may be called
// from any thread.
//
// Who may connect: a request whose Host names this machine's loopback, and
// that no web page made (any Origin is refused). The first keeps a page that
// rebinds its own host name to 127.0.0.1 out, the second every other page: a
// browser always says which origin opened a WebSocket.

#include "cdp/cdp_pipe.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace bro::cdp {

class Server {
public:
    enum class Kind { Open, Text, Closed };
    struct Message {
        uint64_t conn = 0;
        Kind kind = Kind::Text;
        std::string text;  // Open: the path connected to; Text: the message
    };
    /// What /json/list says of a target.
    struct Target {
        std::string id, type, title, url;
    };

    Server();
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    /// Listens on 127.0.0.1:`port` (0: any free one, port() says which).
    /// `versionJson` is /json/version's answer, "@PORT@" in it the port.
    bool start(int port, const std::string& browserId, const std::string& versionJson, std::string* why);
    /// Beside that or instead of it: the pipe this process was started with
    /// (cdp_pipe.h), as one connection to the browser, kPipeConn. False when
    /// there is none.
    bool openPipe();
    static constexpr uint64_t kPipeConn = ~uint64_t{0};
    void stop();
    bool running() const {
        return running_.load(std::memory_order_acquire) || piped_.load(std::memory_order_acquire);
    }
    int port() const { return port_; }
    std::string browserUrl() const;

    /// The page thread: what arrived since the last call, in order.
    std::vector<Message> take();
    /// The page thread: waits for something to take() until `until`; false
    /// when that is past or nothing came.
    bool waitArrived(std::chrono::steady_clock::time_point until);
    /// Any thread.
    void send(uint64_t conn, std::string_view text);
    void close(uint64_t conn);
    void setTargets(std::vector<Target> targets);
    /// While set, the page thread is woken ten times a second: something is
    /// waiting for time to pass (a load's network going quiet).
    void setWantTick(bool on);

private:
    struct Conn;

    void run();
    // What the engine's thread left to be sent, to the connections it is for.
    void handOut();
    void wakeThread();
    void acceptOne();
    bool readFrom(Conn& c);   // false: the connection is over
    bool writeTo(Conn& c);
    bool handleHttp(Conn& c);
    bool handleFrames(Conn& c);
    void post(uint64_t conn, Kind kind, std::string text);
    std::string listJson();

    Pipe pipe_;
    std::atomic<bool> piped_{false};
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stopping_{false};
    std::atomic<bool> wantTick_{false};
    int port_ = 0;
    std::string browserId_;
    std::string version_;
    intptr_t listener_ = -1;
    intptr_t wake_ = -1;  // a UDP socket connected to itself
    std::vector<std::unique_ptr<Conn>> conns_;  // the thread's own
    uint64_t nextConn_ = 1;

    std::mutex mu_;
    std::condition_variable arrived_;                       // in_ has something
    std::vector<Message> in_;                               // under mu_
    std::deque<std::pair<uint64_t, std::string>> out_;      // under mu_: framed bytes; "" closes
    std::vector<Target> targets_;                           // under mu_
};

}  // namespace bro::cdp
