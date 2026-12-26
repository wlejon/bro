#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "cdp/cdp_server.h"

#include "util/json_out.h"
#include "util/main_loop_wake.h"
#include "util/sha.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <utility>

namespace bro::cdp {

namespace {

#ifdef _WIN32
using Sock = SOCKET;
using PollFd = WSAPOLLFD;
int pollSockets(PollFd* fds, size_t n, int ms) { return WSAPoll(fds, static_cast<ULONG>(n), ms); }
void closeSock(Sock s) { closesocket(s); }
bool wouldBlock() { return WSAGetLastError() == WSAEWOULDBLOCK; }
void setNonBlocking(Sock s) {
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
}
bool startSockets() {
    static const bool ok = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return ok;
}
constexpr int kSendFlags = 0;
#else
using Sock = int;
using PollFd = pollfd;
int pollSockets(PollFd* fds, size_t n, int ms) { return ::poll(fds, static_cast<nfds_t>(n), ms); }
void closeSock(Sock s) { ::close(s); }
bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
void setNonBlocking(Sock s) {
    ::fcntl(s, F_SETFL, ::fcntl(s, F_GETFL, 0) | O_NONBLOCK);
    ::fcntl(s, F_SETFD, FD_CLOEXEC);
}
bool startSockets() { return true; }
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif
#endif

bool valid(Sock s) {
#ifdef _WIN32
    return s != INVALID_SOCKET;
#else
    return s >= 0;
#endif
}

constexpr size_t kMaxConnections = 64;
constexpr size_t kMaxRequest = 64 * 1024;
constexpr size_t kMaxMessage = size_t{256} * 1024 * 1024;

sockaddr_in loopback(int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<uint16_t>(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return a;
}

int boundPort(Sock s) {
    sockaddr_in a{};
    socklen_t n = sizeof a;
    if (::getsockname(s, reinterpret_cast<sockaddr*>(&a), &n) != 0) return 0;
    return ntohs(a.sin_port);
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string trimmed(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return std::string(s);
}

// "localhost:9222", "127.0.0.1:9222", "[::1]:9222", without the port.
bool isLoopbackHost(const std::string& header) {
    std::string h = lower(trimmed(header));
    if (!h.empty() && h[0] == '[') {
        const size_t close = h.find(']');
        return close != std::string::npos && h.substr(0, close + 1) == "[::1]";
    }
    if (const size_t colon = h.find(':'); colon != std::string::npos) h.resize(colon);
    return h == "localhost" || h == "127.0.0.1";
}

// RFC 6455 4.2.2: base64 of the SHA-1 of the key and this GUID.
std::string acceptKey(const std::string& key) {
    util::Sha1 h;
    const std::string text = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    h.update(text.data(), text.size());
    const std::string hex = h.hex();
    std::vector<uint8_t> bytes;
    for (size_t i = 0; i + 1 < hex.size(); i += 2)
        bytes.push_back(static_cast<uint8_t>(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return util::base64Encode(bytes.data(), bytes.size());
}

std::string frame(uint8_t opcode, std::string_view payload) {
    std::string out;
    out.reserve(payload.size() + 10);
    out += static_cast<char>(0x80 | opcode);
    const uint64_t n = payload.size();
    if (n < 126) {
        out += static_cast<char>(n);
    } else if (n <= 0xffff) {
        out += static_cast<char>(126);
        out += static_cast<char>(n >> 8);
        out += static_cast<char>(n & 0xff);
    } else {
        out += static_cast<char>(127);
        for (int shift = 56; shift >= 0; shift -= 8) out += static_cast<char>((n >> shift) & 0xff);
    }
    out.append(payload);
    return out;
}

std::string httpReply(int status, const char* reason, const std::string& body,
                      const char* type = "application/json; charset=UTF-8") {
    return "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\nContent-Type: " + type +
           "\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\nCache-Control: no-cache\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n" + body;
}

}  // namespace

struct Server::Conn {
    uint64_t id = 0;
    Sock sock{};
    bool webSocket = false;
    bool closing = false;    // close once `out` is written
    std::string in;
    std::string out;
    size_t sent = 0;
    std::string message;     // the fragments of one message so far
    bool inMessage = false;
};

Server::Server() = default;
Server::~Server() { stop(); }

bool Server::start(int port, const std::string& browserId, const std::string& versionJson, std::string* why) {
    auto fail = [&](const std::string& text) {
        if (why) *why = text;
        if (listener_ != -1) closeSock(static_cast<Sock>(listener_));
        if (wake_ != -1) closeSock(static_cast<Sock>(wake_));
        listener_ = wake_ = -1;
        return false;
    };
    if (running()) return fail("already serving");
    if (port < 0 || port > 65535) return fail("no such port: " + std::to_string(port));
    if (!startSockets()) return fail("no sockets on this system");

    const Sock listener = ::socket(AF_INET, SOCK_STREAM, 0);
    if (!valid(listener)) return fail("could not make a socket");
    listener_ = static_cast<intptr_t>(listener);
#ifdef _WIN32
    // Another program may not take the same port beside us and answer for it.
    const BOOL exclusive = TRUE;
    ::setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof exclusive);
#else
    const int reuse = 1;
    ::setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof reuse);
#endif
    sockaddr_in addr = loopback(port);
    if (::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || ::listen(listener, 16) != 0)
        return fail("port " + std::to_string(port) + " is taken");
    setNonBlocking(listener);

    const Sock wake = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (!valid(wake)) return fail("could not make a socket");
    wake_ = static_cast<intptr_t>(wake);
    sockaddr_in self = loopback(0);
    if (::bind(wake, reinterpret_cast<sockaddr*>(&self), sizeof self) != 0) return fail("could not bind a socket");
    self = loopback(boundPort(wake));
    if (::connect(wake, reinterpret_cast<sockaddr*>(&self), sizeof self) != 0) return fail("could not connect a socket");
    setNonBlocking(wake);

    port_ = boundPort(listener);
    browserId_ = browserId;
    version_ = versionJson;
    if (const size_t at = version_.find("@PORT@"); at != std::string::npos)
        version_.replace(at, 6, std::to_string(port_));
    stopping_.store(false, std::memory_order_relaxed);
    running_.store(true, std::memory_order_release);
    thread_ = std::thread([this] { run(); });
    return true;
}

bool Server::openPipe() {
    if (piped_.load() || !Pipe::given()) return false;
    post(kPipeConn, Kind::Open, "/devtools/browser");  // before the first message
    piped_.store(pipe_.open([this](std::string text) { post(kPipeConn, Kind::Text, std::move(text)); },
                            [this] { post(kPipeConn, Kind::Closed, {}); }),
                 std::memory_order_release);
    return piped_.load();
}

void Server::stop() {
    if (piped_.exchange(false)) pipe_.close();
    if (thread_.joinable()) {
        stopping_.store(true, std::memory_order_release);
        wakeThread();
        thread_.join();
        running_.store(false, std::memory_order_release);
        closeSock(static_cast<Sock>(listener_));
        closeSock(static_cast<Sock>(wake_));
        listener_ = wake_ = -1;
    }
    std::lock_guard<std::mutex> lk(mu_);
    in_.clear();
    out_.clear();
}

std::string Server::browserUrl() const {
    return "ws://127.0.0.1:" + std::to_string(port_) + "/devtools/browser/" + browserId_;
}

std::vector<Server::Message> Server::take() {
    std::lock_guard<std::mutex> lk(mu_);
    return std::exchange(in_, {});
}

bool Server::waitArrived(std::chrono::steady_clock::time_point until) {
    if (std::chrono::steady_clock::now() >= until) return false;
    std::unique_lock<std::mutex> lk(mu_);
    return arrived_.wait_until(lk, until, [this] { return !in_.empty(); });
}

void Server::send(uint64_t conn, std::string_view text) {
    if (conn == kPipeConn) return pipe_.send(text);
    std::string bytes = frame(0x1, text);
    {
        std::lock_guard<std::mutex> lk(mu_);
        out_.emplace_back(conn, std::move(bytes));
    }
    wakeThread();
}

void Server::close(uint64_t conn) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        out_.emplace_back(conn, std::string());
    }
    wakeThread();
}

void Server::setTargets(std::vector<Target> targets) {
    std::lock_guard<std::mutex> lk(mu_);
    targets_ = std::move(targets);
}

void Server::setWantTick(bool on) {
    if (wantTick_.exchange(on) != on && on) wakeThread();
}

void Server::wakeThread() {
    const char b = 1;
    if (wake_ != -1) ::send(static_cast<Sock>(wake_), &b, 1, kSendFlags);
}

void Server::post(uint64_t conn, Kind kind, std::string text) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        in_.push_back({conn, kind, std::move(text)});
    }
    arrived_.notify_one();
    util::wakeMainLoop();
}

void Server::run() {
    std::vector<PollFd> fds;
    while (!stopping_.load(std::memory_order_acquire)) {
        fds.clear();
        PollFd p{};
        p.events = POLLIN;
        p.fd = static_cast<Sock>(listener_);
        fds.push_back(p);
        p.fd = static_cast<Sock>(wake_);
        fds.push_back(p);
        for (const auto& c : conns_) {
            p.fd = c->sock;
            p.events = static_cast<short>(c->closing ? 0 : POLLIN);
            if (c->sent < c->out.size()) p.events = static_cast<short>(p.events | POLLOUT);
            fds.push_back(p);
        }
        const bool tick = wantTick_.load(std::memory_order_relaxed);
        const int ready = pollSockets(fds.data(), fds.size(), tick ? 100 : 5000);
        if (tick) util::wakeMainLoop();
        if (stopping_.load(std::memory_order_acquire)) break;

        if (ready > 0 && fds[1].revents) {
            char sink[256];
            while (::recv(static_cast<Sock>(wake_), sink, sizeof sink, 0) > 0) {
            }
        }
        std::vector<bool> over(conns_.size(), false);
        for (size_t i = 0; i < conns_.size() && ready > 0; ++i) {
            const short ev = fds[i + 2].revents;
            if (ev & (POLLERR | POLLNVAL)) over[i] = true;
            else if ((ev & (POLLIN | POLLHUP)) && !conns_[i]->closing) over[i] = !readFrom(*conns_[i]);
            else if (ev & POLLHUP) over[i] = true;
        }
        handOut();
        for (size_t i = 0; i < conns_.size(); ++i) {
            if (over[i]) continue;
            if (!writeTo(*conns_[i])) over[i] = true;
            else if (conns_[i]->closing && conns_[i]->sent >= conns_[i]->out.size()) over[i] = true;
        }
        std::vector<std::unique_ptr<Conn>> keep;
        for (size_t i = 0; i < conns_.size(); ++i) {
            if (!over[i]) {
                keep.push_back(std::move(conns_[i]));
                continue;
            }
            closeSock(conns_[i]->sock);
            if (conns_[i]->webSocket) post(conns_[i]->id, Kind::Closed, {});
        }
        conns_.swap(keep);
        if (ready > 0 && fds[0].revents) acceptOne();
    }
    // The reply to Browser.close may have been sent the moment before the stop.
    handOut();
    for (auto& c : conns_) {
        writeTo(*c);  // what fits
        closeSock(c->sock);
    }
    conns_.clear();
}

void Server::handOut() {
    std::deque<std::pair<uint64_t, std::string>> out;
    {
        std::lock_guard<std::mutex> lk(mu_);
        out.swap(out_);
    }
    for (auto& [id, bytes] : out) {
        for (auto& c : conns_) {
            if (c->id != id || c->closing) continue;
            if (bytes.empty()) {
                c->out += frame(0x8, std::string_view("\x03\xe8", 2));  // 1000, a normal end
                c->closing = true;
            } else {
                c->out += bytes;
            }
        }
    }
}

void Server::acceptOne() {
    const Sock s = ::accept(static_cast<Sock>(listener_), nullptr, nullptr);
    if (!valid(s)) return;
    if (conns_.size() >= kMaxConnections) return closeSock(s);
    setNonBlocking(s);
    const int on = 1;
    ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
#ifdef SO_NOSIGPIPE
    ::setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    auto c = std::make_unique<Conn>();
    c->id = nextConn_++;
    c->sock = s;
    conns_.push_back(std::move(c));
}

bool Server::readFrom(Conn& c) {
    std::vector<char> buf(64 * 1024);
    for (;;) {
        const auto n = ::recv(c.sock, buf.data(), static_cast<int>(buf.size()), 0);
        if (n == 0) return false;
        if (n < 0) {
            if (wouldBlock()) break;
            return false;
        }
        c.in.append(buf.data(), static_cast<size_t>(n));
        if (c.in.size() > kMaxMessage + 16) return false;
        if (static_cast<size_t>(n) < buf.size()) break;
    }
    return c.webSocket ? handleFrames(c) : handleHttp(c);
}

bool Server::writeTo(Conn& c) {
    while (c.sent < c.out.size()) {
        const size_t left = std::min<size_t>(c.out.size() - c.sent, size_t{1} << 20);
        const auto n = ::send(c.sock, c.out.data() + c.sent, static_cast<int>(left), kSendFlags);
        if (n < 0) return wouldBlock();
        c.sent += static_cast<size_t>(n);
    }
    c.out.clear();
    c.sent = 0;
    return true;
}

std::string Server::listJson() {
    std::vector<Target> targets;
    {
        std::lock_guard<std::mutex> lk(mu_);
        targets = targets_;
    }
    const std::string host = "127.0.0.1:" + std::to_string(port_);
    util::JsonOut j;
    j.beginArray();
    for (const Target& t : targets) {
        j.beginObject().key("description").string("");
        j.key("devtoolsFrontendUrl").string("/devtools/inspector.html?ws=" + host + "/devtools/page/" + t.id);
        j.key("id").string(t.id).key("title").string(t.title).key("type").string(t.type).key("url").string(t.url);
        j.key("webSocketDebuggerUrl").string("ws://" + host + "/devtools/page/" + t.id).endObject();
    }
    j.endArray();
    return j.take();
}

// One request, answered whole: the endpoints of Chrome's HTTP side that say
// what there is, and the WebSocket upgrade.
bool Server::handleHttp(Conn& c) {
    const size_t end = c.in.find("\r\n\r\n");
    if (end == std::string::npos) return c.in.size() <= kMaxRequest;
    const std::string head = c.in.substr(0, end);
    c.in.erase(0, end + 4);

    auto answer = [&](std::string text) {
        c.out += text;
        c.closing = true;
        return true;
    };
    std::map<std::string, std::string> headers;
    size_t line = head.find("\r\n");
    const std::string request = head.substr(0, line);
    while (line != std::string::npos) {
        const size_t from = line + 2;
        line = head.find("\r\n", from);
        const std::string text = head.substr(from, line == std::string::npos ? line : line - from);
        if (const size_t colon = text.find(':'); colon != std::string::npos)
            headers[lower(text.substr(0, colon))] = trimmed(std::string_view(text).substr(colon + 1));
    }
    const size_t a = request.find(' '), b = request.rfind(' ');
    if (a == std::string::npos || b <= a) return answer(httpReply(400, "Bad Request", ""));
    const std::string method = request.substr(0, a);
    std::string path = request.substr(a + 1, b - a - 1);
    if (const size_t query = path.find('?'); query != std::string::npos) path.resize(query);

    if (!isLoopbackHost(headers["host"]))
        return answer(httpReply(403, "Forbidden", "Host header is not this machine's loopback.\n", "text/plain"));
    // DevTools' own front end, opened by Chrome, is no web page.
    if (const std::string& origin = headers["origin"]; !origin.empty() && origin != "devtools://devtools")
        return answer(httpReply(403, "Forbidden", "Web origins may not use this endpoint.\n", "text/plain"));

    if (lower(headers["upgrade"]) == "websocket") {
        const bool browser = !browserId_.empty() && path == "/devtools/browser/" + browserId_;
        bool page = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (const Target& t : targets_) page = page || path == "/devtools/page/" + t.id;
        }
        const std::string key = headers["sec-websocket-key"];
        if (!browser && !page) return answer(httpReply(404, "Not Found", "No such target.\n", "text/plain"));
        if (key.empty() || method != "GET") return answer(httpReply(400, "Bad Request", ""));
        c.out += "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                 "Sec-WebSocket-Accept: " + acceptKey(key) + "\r\n\r\n";
        c.webSocket = true;
        post(c.id, Kind::Open, path);
        return handleFrames(c);
    }
    if (method != "GET") return answer(httpReply(405, "Method Not Allowed", "bro shows one page.\n", "text/plain"));
    while (path.size() > 1 && path.back() == '/') path.pop_back();
    if (path == "/json/version") return answer(httpReply(200, "OK", version_));
    if (path == "/json" || path == "/json/list") return answer(httpReply(200, "OK", listJson()));
    return answer(httpReply(404, "Not Found", "Unknown path. There is /json/version and /json/list.\n", "text/plain"));
}

bool Server::handleFrames(Conn& c) {
    size_t at = 0;
    bool open = true;
    while (open) {
        const size_t have = c.in.size() - at;
        if (have < 2) break;
        const auto* p = reinterpret_cast<const uint8_t*>(c.in.data()) + at;
        const bool fin = (p[0] & 0x80) != 0;
        const uint8_t opcode = p[0] & 0x0f;
        uint64_t n = p[1] & 0x7f;
        size_t head = 2;
        if (!(p[1] & 0x80)) return false;  // a client's frames are masked
        if (n == 126) {
            if (have < 4) break;
            n = (uint64_t{p[2]} << 8) | p[3];
            head = 4;
        } else if (n == 127) {
            if (have < 10) break;
            n = 0;
            for (int i = 0; i < 8; ++i) n = (n << 8) | p[2 + i];
            head = 10;
        }
        if (n > kMaxMessage || c.message.size() + n > kMaxMessage) return false;
        if (have < head + 4 + n) break;
        const uint8_t* mask = p + head;
        const uint8_t* data = mask + 4;
        std::string payload(static_cast<size_t>(n), '\0');
        for (size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<char>(data[i] ^ mask[i & 3]);
        at += head + 4 + static_cast<size_t>(n);

        switch (opcode) {
        case 0x0:
        case 0x1:
        case 0x2:
            if ((opcode == 0) != c.inMessage) return false;
            c.message += payload;
            c.inMessage = !fin;
            if (fin) post(c.id, Kind::Text, std::exchange(c.message, {}));
            break;
        case 0x8:
            c.out += frame(0x8, std::string_view(payload).substr(0, 2));
            c.closing = true;
            open = false;
            break;
        case 0x9: c.out += frame(0xA, payload); break;
        case 0xA: break;
        default: return false;
        }
    }
    c.in.erase(0, at);
    return true;
}

}  // namespace bro::cdp
