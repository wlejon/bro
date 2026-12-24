#pragma once
// Data channels over one SCTP association: the establishment protocol
// (RFC 8832) and the rules of RFC 8831 for opening, sending and closing.
//
// Bytes in, bytes out: `receive` takes what DTLS opened, and `sendPacket` is
// called with what DTLS is to seal. Callbacks are called at the end of the call
// that caused them, never from inside another callback, and may call anything
// here; only the DataTransport itself must not be destroyed from one.
//
// A channel is known by a handle for as long as it lives. Its stream id comes
// from the application, or when the DTLS roles are known: even for the client,
// odd for the server.

#include "net/rtc/session/sctp_association.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::net::rtc {

using ChannelHandle = uint32_t;  // never 0

struct ChannelInit {
    std::string label;
    std::string protocol;
    bool ordered = true;
    std::optional<uint16_t> maxRetransmits;     // at most one of these two
    std::optional<uint16_t> maxPacketLifeTime;  // in milliseconds
    bool negotiated = false;                    // the application at the other end makes it too
    std::optional<uint16_t> id;                 // has to be there when negotiated
    uint16_t priority = 256;                    // 128 very low, 256 low, 512 medium, 1024 high
};

enum class ChannelState { Connecting, Open, Closing, Closed };

enum class CreateError { None, BadOptions, BadId, IdInUse, NoIdLeft, Closed };
enum class SendError { None, NotOpen, TooLarge, QueueFull };

struct DataTransportCallbacks {
    std::function<void(ByteSpan packet)> sendPacket;
    std::function<void()> onConnected;
    /// The association is over; every channel has been closed. `error` is empty
    /// when it ended in good order.
    std::function<void(const std::string& error)> onDisconnected;
    /// The other end made a channel. It is open. The strings are the peer's
    /// bytes, which need not be valid UTF-8.
    std::function<void(ChannelHandle, const ChannelInit&)> onChannel;
    std::function<void(ChannelHandle)> onOpen;
    std::function<void(ChannelHandle, bool text, Buffer data)> onMessage;
    /// bufferedAmount fell to the threshold or below it.
    std::function<void(ChannelHandle)> onBufferedAmountLow;
    std::function<void(ChannelHandle)> onClosing;
    /// `error` is empty when the channel was closed in good order.
    std::function<void(ChannelHandle, const std::string& error)> onClosed;
};

class DataTransport {
public:
    explicit DataTransport(DataTransportCallbacks callbacks, SctpConfig config = {});
    ~DataTransport();
    DataTransport(const DataTransport&) = delete;
    DataTransport& operator=(const DataTransport&) = delete;

    /// DTLS is up. `remoteMaxMessage` is the peer's a=max-message-size, 0 for no limit.
    void start(bool dtlsClient, size_t remoteMaxMessage, double now);
    void setRemoteMaxMessage(size_t bytes) { remoteMaxMessage_ = bytes; }
    void receive(ByteSpan packet, double now);
    void tick(double now);
    double nextTimeout() const { return association_.nextTimeout(); }

    /// Makes a channel, before or after start(). 0 when `error` says why not.
    /// When the association is up already the channel is open on return, and
    /// onOpen is not called for it.
    ChannelHandle create(const ChannelInit& init, double now, CreateError& error);
    SendError sendText(ChannelHandle channel, std::string_view text, double now);
    SendError sendBinary(ChannelHandle channel, ByteSpan data, double now);
    /// Closes once all that is buffered has gone out.
    void close(ChannelHandle channel, double now);
    /// Ends everything at once and tells the other end.
    void abort(double now);

    ChannelState channelState(ChannelHandle channel) const;  // Closed when there is none
    const ChannelInit* channelInit(ChannelHandle channel) const;  // `id` is set once known
    size_t bufferedAmount(ChannelHandle channel) const;
    void setBufferedAmountLowThreshold(ChannelHandle channel, size_t bytes);

    const SctpAssociation& association() const { return association_; }
    size_t maxMessage() const { return remoteMaxMessage_; }

private:
    struct Channel {
        ChannelInit init;
        ChannelState state = ChannelState::Connecting;
        bool ours = false;    // we told the other end of it, or will
        bool heard = false;   // the other end knows of it, so order is no matter now
        bool outReset = false;
        bool inReset = false;
        size_t lowThreshold = 0;
        size_t lastBuffered = 0;
    };

    using Call = std::function<void()>;

    SendError sendMessage(ChannelHandle handle, bool text, ByteSpan data, double now);
    void sendOpen(Channel& channel, double now);
    bool pickId(Channel& channel);
    void open(ChannelHandle handle, Channel& channel, double now);
    void startClosing(ChannelHandle handle, Channel& channel, double now);
    void finishClosing(ChannelHandle handle);
    void onMessage(SctpEvent& event, double now);
    void onControl(uint16_t stream, ByteSpan data, double now);
    void onIncomingReset(uint16_t stream, double now);
    void onOutgoingReset(uint16_t stream);
    void closeAll(const std::string& error);
    void settle(double now);
    Channel* byStream(uint16_t stream, ChannelHandle& handle);

    DataTransportCallbacks callbacks_;
    SctpAssociation association_;
    std::map<ChannelHandle, Channel> channels_;
    std::unordered_map<uint16_t, ChannelHandle> streams_;
    std::set<uint16_t> refused_;  // streams being reset that have no channel
    std::deque<Call> calls_;
    ChannelHandle nextHandle_ = 1;
    size_t remoteMaxMessage_ = 65536;
    bool started_ = false;
    bool connected_ = false;
    bool closed_ = false;
    bool client_ = false;
    bool settling_ = false;
};

}  // namespace bro::net::rtc
