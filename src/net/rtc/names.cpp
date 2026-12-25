#include "net/rtc/names.h"

#include "net/crypto.h"
#include "net/rtc/transport/stun.h"
#include "net/rtc/transport/transport_host.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <iterator>
#include <optional>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace bro::net::rtc {

namespace {

#ifdef _WIN32
using Socket = SOCKET;
const Socket kNoSocket = INVALID_SOCKET;
void closeSocket(Socket s) { closesocket(s); }
void startSockets() {
    static const bool started = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    (void)started;
}
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
void closeSocket(Socket s) { ::close(s); }
void startSockets() {}
#endif

constexpr uint16_t kPort = 5353;
constexpr uint32_t kGroup = 0xE00000FB;  // 224.0.0.251
constexpr uint16_t kTypeA = 1, kTypeAaaa = 28, kTypeAny = 255;
constexpr int64_t kGiveUpAfter = 8000;  // ms
constexpr int64_t kLookAgainEvery = 50;

int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

void add16(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(static_cast<uint8_t>(v >> 8));
    b.push_back(static_cast<uint8_t>(v));
}

void addName(std::vector<uint8_t>& b, std::string_view name) {
    while (!name.empty()) {
        const size_t dot = std::min(name.find('.'), name.size());
        const size_t size = std::min<size_t>(dot, 63);
        b.push_back(static_cast<uint8_t>(size));
        b.insert(b.end(), name.begin(), name.begin() + static_cast<ptrdiff_t>(size));
        name.remove_prefix(std::min(dot + 1, name.size()));
    }
    b.push_back(0);
}

// The name at `at`, which moves behind it; nullopt when it is malformed.
std::optional<std::string> readName(const std::vector<uint8_t>& m, size_t& at) {
    std::string name;
    size_t p = at;
    bool jumped = false;
    for (int steps = 0; steps < 64; ++steps) {
        if (p >= m.size()) return std::nullopt;
        const uint8_t n = m[p];
        if (n == 0) {
            if (!jumped) at = p + 1;
            return lower(name);
        }
        if ((n & 0xC0) == 0xC0) {
            if (p + 1 >= m.size()) return std::nullopt;
            if (!jumped) at = p + 2;
            jumped = true;
            p = static_cast<size_t>(n & 0x3F) << 8 | m[p + 1];
            continue;
        }
        if ((n & 0xC0) != 0 || p + 1 + n > m.size() || name.size() + n > 255) return std::nullopt;
        if (!name.empty()) name += '.';
        name.append(reinterpret_cast<const char*>(m.data()) + p + 1, n);
        p += 1u + n;
    }
    return std::nullopt;
}

uint16_t read16(const std::vector<uint8_t>& m, size_t at) { return static_cast<uint16_t>(m[at] << 8 | m[at + 1]); }

std::vector<uint8_t> questionFor(const std::string& name) {
    std::vector<uint8_t> b;
    for (const uint32_t v : {0u, 0u, 2u, 0u, 0u, 0u}) add16(b, v);
    for (const uint16_t type : {kTypeA, kTypeAaaa}) {
        addName(b, name);
        add16(b, type);
        add16(b, 1);
    }
    return b;
}

std::vector<uint8_t> answerFor(const std::string& name, const NetAddress& address) {
    const bool v4 = isIpv4(address);
    std::vector<uint8_t> b;
    for (const uint32_t v : {0u, 0x8400u, 0u, 1u, 0u, 0u}) add16(b, v);
    addName(b, name);
    add16(b, v4 ? kTypeA : kTypeAaaa);
    add16(b, 0x8001);  // ours alone
    add16(b, 0);
    add16(b, 120);
    add16(b, v4 ? 4 : 16);
    b.insert(b.end(), address.ip.begin() + (v4 ? 12 : 0), address.ip.end());
    return b;
}

std::string newName() {
    std::array<uint8_t, 16> r;
    randomBytes(r);
    r[6] = static_cast<uint8_t>((r[6] & 0x0F) | 0x40);
    r[8] = static_cast<uint8_t>((r[8] & 0x3F) | 0x80);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string text;
    for (size_t i = 0; i < r.size(); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) text += '-';
        text += kHex[r[i] >> 4];
        text += kHex[r[i] & 15];
    }
    return text + ".local";
}

std::vector<NetAddress> systemLookup(const std::string& host, uint16_t port) {
    startSockets();
    std::vector<NetAddress> out;
    addrinfo hints{};
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* first = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &first) != 0) return out;
    for (const addrinfo* i = first; i; i = i->ai_next) {
        NetAddress a;
        a.port = port;
        if (i->ai_family == AF_INET) {
            sockaddr_in v4;
            std::memcpy(&v4, i->ai_addr, sizeof v4);
            a.ip[10] = a.ip[11] = 0xFF;
            std::memcpy(a.ip.data() + 12, &v4.sin_addr, 4);
        } else if (i->ai_family == AF_INET6) {
            sockaddr_in6 v6;
            std::memcpy(&v6, i->ai_addr, sizeof v6);
            std::memcpy(a.ip.data(), &v6.sin6_addr, 16);
        } else {
            continue;
        }
        if (std::find(out.begin(), out.end(), a) == out.end()) out.push_back(a);
    }
    freeaddrinfo(first);
    std::stable_partition(out.begin(), out.end(), isIpv4);
    return out;
}

}  // namespace

// One socket for each of this machine's IPv4 addresses, on the port that all
// who speak multicast DNS share.
class Names::Multicast {
public:
    Multicast() {
        startSockets();
        for (const NetAddress& a : localAddresses(0))
            if (isIpv4(a)) open(a);
    }
    ~Multicast() {
        for (const Socket s : sockets_) closeSocket(s);
    }

    bool empty() const { return sockets_.empty(); }

    void send(const std::vector<uint8_t>& message) {
        for (size_t i = 0; i < sockets_.size(); ++i) sendOn(i, message);
    }
    void sendOn(size_t i, const std::vector<uint8_t>& message) {
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_port = htons(kPort);
        to.sin_addr.s_addr = htonl(kGroup);
#ifdef _WIN32
        const int size = static_cast<int>(message.size());
#else
        const size_t size = message.size();
#endif
        (void)sendto(sockets_[i], reinterpret_cast<const char*>(message.data()), size, 0,
                     reinterpret_cast<const sockaddr*>(&to), sizeof to);
    }

    /// What arrives within `ms`: the message and the socket it came on.
    std::optional<std::pair<std::vector<uint8_t>, size_t>> receive(int64_t ms) {
        fd_set ready;
        FD_ZERO(&ready);
        Socket highest = 0;
        for (const Socket s : sockets_) {
            FD_SET(s, &ready);
            highest = std::max(highest, s);
        }
        timeval time{};
        time.tv_usec = static_cast<decltype(time.tv_usec)>(ms * 1000);
        if (select(static_cast<int>(highest) + 1, &ready, nullptr, nullptr, &time) <= 0) return std::nullopt;
        for (size_t i = 0; i < sockets_.size(); ++i) {
            if (!FD_ISSET(sockets_[i], &ready)) continue;
            std::vector<uint8_t> message(9000);
#ifdef _WIN32
            const int room = static_cast<int>(message.size());
#else
            const size_t room = message.size();
#endif
            const auto n = recv(sockets_[i], reinterpret_cast<char*>(message.data()), room, 0);
            if (n <= 0) continue;
            message.resize(static_cast<size_t>(n));
            return std::pair{std::move(message), i};
        }
        return std::nullopt;
    }

private:
    template <typename T>
    static bool set(Socket s, int level, int name, const T& value) {
        return setsockopt(s, level, name, reinterpret_cast<const char*>(&value), sizeof value) == 0;
    }

    void open(const NetAddress& address) {
        const Socket s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == kNoSocket) return;
#ifndef _WIN32
        if (s >= FD_SETSIZE) {
            closeSocket(s);
            return;
        }
        fcntl(s, F_SETFD, FD_CLOEXEC);
        fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
#else
        u_long on = 1;
        ioctlsocket(s, FIONBIO, &on);
#endif
        set(s, SOL_SOCKET, SO_REUSEADDR, int{1});
#ifdef SO_REUSEPORT
        set(s, SOL_SOCKET, SO_REUSEPORT, int{1});
#endif
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_port = htons(kPort);
        in_addr ours{};
        std::memcpy(&ours, address.ip.data() + 12, 4);
        ip_mreq group{};
        group.imr_multiaddr.s_addr = htonl(kGroup);
        group.imr_interface = ours;
#ifdef _WIN32
        const DWORD reach = 255, loop = 1;
#else
        const unsigned char reach = 255, loop = 1;
#endif
        const bool ok = bind(s, reinterpret_cast<const sockaddr*>(&at), sizeof at) == 0 &&
                        set(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, group) && set(s, IPPROTO_IP, IP_MULTICAST_IF, ours);
        if (!ok) {
            closeSocket(s);
            return;
        }
        set(s, IPPROTO_IP, IP_MULTICAST_TTL, reach);
        set(s, IPPROTO_IP, IP_MULTICAST_LOOP, loop);
        sockets_.push_back(s);
    }

    std::vector<Socket> sockets_;
};

Names::Names() : lookups_(std::make_shared<Lookups>()) {}

Names::~Names() { stop(); }

void Names::stop() {
    {
        const std::lock_guard<std::mutex> lock(lookups_->mutex);
        lookups_->stopped = true;
    }
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stopped_ = true;
        asked_.clear();
    }
    changed_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void Names::lookup(const std::string& host, uint16_t port, Found found) {
    // The system may take long over it, and cannot be told to stop.
    std::thread([state = lookups_, host, port, found = std::move(found)] {
        std::vector<NetAddress> all = systemLookup(host, port);
        const std::lock_guard<std::mutex> lock(state->mutex);
        if (!state->stopped) found(std::move(all));
    }).detach();
}

void Names::ensureThread() {
    if (!thread_.joinable()) thread_ = std::thread(&Names::run, this);
    changed_.notify_all();
}

std::string Names::nameOf(const NetAddress& address) {
    const std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& [name, ours] : ours_)
        if (ours.ip == address.ip) return name;
    std::string name = newName();
    NetAddress plain = address;
    plain.port = 0;
    ours_.emplace(name, plain);
    if (!stopped_) ensureThread();
    return name;
}

void Names::resolveLocal(const std::string& given, Found found) {
    const std::string name = lower(given);
    std::vector<NetAddress> known;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (stopped_) return;
        if (const auto it = ours_.find(name); it != ours_.end()) {
            known.push_back(it->second);
        } else {
            Asked& a = asked_[name];
            if (a.found.empty()) a.since = a.askAt = nowMs();
            a.found.push_back(std::move(found));
            ensureThread();
            return;
        }
    }
    found(std::move(known));
}

void Names::take(const std::vector<uint8_t>& m, Multicast& sockets, size_t from) {
    if (m.size() < 12) return;
    const bool answer = m[2] & 0x80;
    const int questions = read16(m, 4), answers = read16(m, 6) + read16(m, 8) + read16(m, 10);
    size_t at = 12;
    std::vector<std::vector<uint8_t>> replies;
    for (int i = 0; i < questions; ++i) {
        const auto name = readName(m, at);
        if (!name || at + 4 > m.size()) return;
        const uint16_t type = read16(m, at);
        at += 4;
        if (answer) continue;
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto it = ours_.find(*name);
        if (it == ours_.end()) continue;
        if (type == kTypeAny || type == (isIpv4(it->second) ? kTypeA : kTypeAaaa)) replies.push_back(answerFor(*name, it->second));
    }
    for (const std::vector<uint8_t>& r : replies) sockets.sendOn(from, r);
    if (!answer) return;

    std::map<std::string, std::vector<NetAddress>> found;
    for (int i = 0; i < answers; ++i) {
        const auto name = readName(m, at);
        if (!name || at + 10 > m.size()) break;
        const uint16_t type = read16(m, at);
        const size_t size = read16(m, at + 8);
        at += 10;
        if (at + size > m.size()) break;
        NetAddress a;
        if (type == kTypeA && size == 4) {
            a.ip[10] = a.ip[11] = 0xFF;
            std::memcpy(a.ip.data() + 12, m.data() + at, 4);
            found[*name].push_back(a);
        } else if (type == kTypeAaaa && size == 16) {
            std::memcpy(a.ip.data(), m.data() + at, 16);
            found[*name].push_back(a);
        }
        at += size;
    }
    for (auto& [name, addresses] : found) {
        std::vector<Found> waiting;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            const auto it = asked_.find(name);
            if (it == asked_.end()) continue;
            waiting = std::move(it->second.found);
            asked_.erase(it);
        }
        for (const Found& f : waiting) f(addresses);
    }
}

void Names::run() {
    std::optional<Multicast> sockets;
    int64_t openedAt = 0;
    for (;;) {
        std::vector<std::string> ask;
        std::vector<Found> none;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            changed_.wait(lock, [&] { return stopped_ || !asked_.empty() || !ours_.empty(); });
            if (stopped_) return;
            const int64_t now = nowMs();
            for (auto it = asked_.begin(); it != asked_.end();) {
                Asked& a = it->second;
                if (now - a.since > kGiveUpAfter) {
                    std::move(a.found.begin(), a.found.end(), std::back_inserter(none));
                    it = asked_.erase(it);
                    continue;
                }
                if (now >= a.askAt) {
                    ask.push_back(it->first);
                    a.askAt = now + (int64_t{250} << std::min(a.times++, 4));
                }
                ++it;
            }
        }
        for (const Found& f : none) f({});
        // A machine moves from one network to another.
        if (const int64_t now = nowMs(); !sockets || now - openedAt > 30'000 || (sockets->empty() && now - openedAt > 2000)) {
            sockets.reset();
            sockets.emplace();
            openedAt = now;
        }
        for (const std::string& name : ask) sockets->send(questionFor(name));
        if (sockets->empty()) {
            std::unique_lock<std::mutex> lock(mutex_);
            changed_.wait_for(lock, std::chrono::milliseconds(200), [&] { return stopped_; });
            continue;
        }
        if (auto got = sockets->receive(kLookAgainEvery)) take(got->first, *sockets, got->second);
    }
}

}  // namespace bro::net::rtc
