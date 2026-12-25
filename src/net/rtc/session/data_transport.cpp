#include "net/rtc/session/data_transport.h"

#include <algorithm>
#include <utility>

namespace bro::net::rtc {

namespace {

enum Ppid : uint32_t {
    kPpidControl = 50,
    kPpidText = 51,
    kPpidBinary = 53,
    kPpidTextEmpty = 56,
    kPpidBinaryEmpty = 57,
};

constexpr uint8_t kControlAck = 2;
constexpr uint8_t kControlOpen = 3;
constexpr uint8_t kTypeRetransmits = 1;
constexpr uint8_t kTypeTimed = 2;
constexpr uint8_t kTypeUnordered = 0x80;

ByteSpan asBytes(std::string_view s) { return {reinterpret_cast<const uint8_t*>(s.data()), s.size()}; }
std::string asString(ByteSpan b) { return {reinterpret_cast<const char*>(b.data()), b.size()}; }

Buffer writeOpen(const ChannelInit& init) {
    uint8_t type = 0;
    uint32_t reliability = 0;
    if (init.maxRetransmits) {
        type = kTypeRetransmits;
        reliability = *init.maxRetransmits;
    } else if (init.maxPacketLifeTime) {
        type = kTypeTimed;
        reliability = *init.maxPacketLifeTime;
    }
    if (!init.ordered) type |= kTypeUnordered;
    ByteWriter w;
    w.u8(kControlOpen);
    w.u8(type);
    w.u16(init.priority);
    w.u32(reliability);
    w.u16(static_cast<uint16_t>(init.label.size()));
    w.u16(static_cast<uint16_t>(init.protocol.size()));
    w.bytes(asBytes(init.label));
    w.bytes(asBytes(init.protocol));
    return w.take();
}

bool readOpen(ByteSpan data, ChannelInit& init) {
    ByteReader r(data);
    r.u8();
    const uint8_t type = r.u8();
    init.priority = r.u16();
    const auto reliability = static_cast<uint16_t>(std::min<uint32_t>(r.u32(), 65535));
    const size_t label = r.u16();
    const size_t protocol = r.u16();
    init.label = asString(r.bytes(label));
    init.protocol = asString(r.bytes(protocol));
    if (!r.ok() || r.left() != 0) return false;
    init.ordered = (type & kTypeUnordered) == 0;
    switch (type & ~kTypeUnordered) {
        case 0: return true;
        case kTypeRetransmits: init.maxRetransmits = reliability; return true;
        case kTypeTimed: init.maxPacketLifeTime = reliability; return true;
        default: return false;
    }
}

}  // namespace

DataTransport::DataTransport(DataTransportCallbacks callbacks, SctpConfig config)
    : callbacks_(std::move(callbacks)), association_(std::move(config)) {}

DataTransport::~DataTransport() = default;

// ---- what the application does --------------------------------------------

void DataTransport::start(bool dtlsClient, size_t remoteMaxMessage, double now) {
    if (started_ || closed_) return;
    started_ = true;
    client_ = dtlsClient;
    remoteMaxMessage_ = remoteMaxMessage;
    std::vector<ChannelHandle> without;
    for (auto& [handle, channel] : channels_) {
        if (channel.init.id) continue;
        if (pickId(channel)) streams_[*channel.init.id] = handle;
        else without.push_back(handle);
    }
    for (const ChannelHandle handle : without) {
        channels_.erase(handle);
        calls_.push_back([this, handle] {
            if (callbacks_.onClosed) callbacks_.onClosed(handle, "no stream is left");
        });
    }
    association_.connect(now);
    settle(now);
}

void DataTransport::receive(ByteSpan packet, double now) {
    association_.receive(packet, now);
    settle(now);
}

void DataTransport::tick(double now) {
    association_.tick(now);
    settle(now);
}

void DataTransport::abort(double now) {
    association_.abort("closed", now);
    settle(now);
}

bool DataTransport::pickId(Channel& channel) {
    const uint32_t limit = connected_ ? association_.outgoingStreams() : 65535u;
    for (uint32_t id = client_ ? 0 : 1; id < limit; id += 2) {
        const auto stream = static_cast<uint16_t>(id);
        if (streams_.count(stream) != 0 || refused_.count(stream) != 0) continue;
        channel.init.id = stream;
        return true;
    }
    return false;
}

ChannelHandle DataTransport::create(const ChannelInit& init, double now, CreateError& error) {
    error = CreateError::None;
    const auto no = [&](CreateError why) {
        error = why;
        return ChannelHandle{0};
    };
    if (closed_) return no(CreateError::Closed);
    if (init.maxRetransmits && init.maxPacketLifeTime) return no(CreateError::BadOptions);
    if (init.label.size() > 65535 || init.protocol.size() > 65535) return no(CreateError::BadOptions);
    if (init.negotiated && !init.id) return no(CreateError::BadOptions);

    Channel channel;
    channel.init = init;
    channel.ours = !init.negotiated;
    channel.heard = init.negotiated;
    if (!init.negotiated) channel.init.id.reset();
    if (channel.init.id) {
        const uint16_t id = *channel.init.id;
        if (id == 65535 || (connected_ && id >= association_.outgoingStreams())) return no(CreateError::BadId);
        if (streams_.count(id) != 0 || refused_.count(id) != 0) return no(CreateError::IdInUse);
    } else if (started_ && !pickId(channel)) {
        return no(CreateError::NoIdLeft);
    }

    const ChannelHandle handle = nextHandle_++;
    if (channel.init.id) streams_[*channel.init.id] = handle;
    Channel& made = channels_.emplace(handle, std::move(channel)).first->second;
    if (connected_) {
        open(handle, made, now);
        settle(now);
    }
    return handle;
}

void DataTransport::open(ChannelHandle, Channel& channel, double now) {
    association_.setWeight(*channel.init.id, channel.init.priority);
    if (channel.ours) sendOpen(channel, now);
    channel.state = ChannelState::Open;
}

void DataTransport::sendOpen(Channel& channel, double now) {
    SctpSendOptions options;
    options.counted = false;
    association_.send(*channel.init.id, kPpidControl, writeOpen(channel.init), options, now);
}

SendError DataTransport::sendText(ChannelHandle channel, std::string_view text, double now) {
    return sendMessage(channel, true, asBytes(text), now);
}

SendError DataTransport::sendBinary(ChannelHandle channel, ByteSpan data, double now) {
    return sendMessage(channel, false, data, now);
}

SendError DataTransport::sendMessage(ChannelHandle handle, bool text, ByteSpan data, double now) {
    const auto it = channels_.find(handle);
    if (it == channels_.end() || it->second.state != ChannelState::Open) return SendError::NotOpen;
    Channel& channel = it->second;
    if (remoteMaxMessage_ != 0 && data.size() > remoteMaxMessage_) return SendError::TooLarge;

    SctpSendOptions options;
    // Until the other end is known to have the channel, nothing may overtake
    // the message that opens it.
    options.unordered = !channel.init.ordered && channel.heard;
    options.maxRetransmits = channel.init.maxRetransmits;
    if (channel.init.maxPacketLifeTime) options.lifetimeMs = *channel.init.maxPacketLifeTime;

    const uint16_t id = *channel.init.id;
    SctpSendResult result;
    if (data.empty()) {
        // SCTP has no empty messages: a zero byte is sent under another number.
        options.counted = false;
        result = association_.send(id, text ? kPpidTextEmpty : kPpidBinaryEmpty, Buffer(1), options, now);
    } else {
        const size_t before = association_.queued(id);
        result = association_.send(id, text ? kPpidText : kPpidBinary, Buffer(data.begin(), data.end()), options, now);
        if (result == SctpSendResult::Ok) channel.lastBuffered = std::max(channel.lastBuffered, before + data.size());
    }
    settle(now);
    switch (result) {
        case SctpSendResult::Ok: return SendError::None;
        case SctpSendResult::QueueFull: return SendError::QueueFull;
        default: return SendError::NotOpen;
    }
}

void DataTransport::close(ChannelHandle handle, double now) {
    const auto it = channels_.find(handle);
    if (it == channels_.end() || it->second.state == ChannelState::Closing) return;
    startClosing(handle, it->second, now);
    settle(now);
}

ChannelState DataTransport::channelState(ChannelHandle handle) const {
    const auto it = channels_.find(handle);
    return it == channels_.end() ? ChannelState::Closed : it->second.state;
}

const ChannelInit* DataTransport::channelInit(ChannelHandle handle) const {
    const auto it = channels_.find(handle);
    return it == channels_.end() ? nullptr : &it->second.init;
}

size_t DataTransport::bufferedAmount(ChannelHandle handle) const {
    const auto it = channels_.find(handle);
    if (it == channels_.end() || !it->second.init.id) return 0;
    return association_.queued(*it->second.init.id);
}

void DataTransport::setBufferedAmountLowThreshold(ChannelHandle handle, size_t bytes) {
    const auto it = channels_.find(handle);
    if (it != channels_.end()) it->second.lowThreshold = bytes;
}

// ---- what happens ---------------------------------------------------------

DataTransport::Channel* DataTransport::byStream(uint16_t stream, ChannelHandle& handle) {
    const auto it = streams_.find(stream);
    if (it == streams_.end()) return nullptr;
    const auto channel = channels_.find(it->second);
    if (channel == channels_.end()) return nullptr;
    handle = it->second;
    return &channel->second;
}

void DataTransport::startClosing(ChannelHandle handle, Channel& channel, double now) {
    channel.state = ChannelState::Closing;
    if (connected_ && channel.init.id) association_.resetStream(*channel.init.id, now);
    else finishClosing(handle);
}

void DataTransport::finishClosing(ChannelHandle handle) {
    const auto it = channels_.find(handle);
    if (it == channels_.end()) return;
    if (it->second.init.id) streams_.erase(*it->second.init.id);
    channels_.erase(it);
    calls_.push_back([this, handle] {
        if (callbacks_.onClosed) callbacks_.onClosed(handle, "");
    });
}

void DataTransport::closeAll(const std::string& error) {
    connected_ = false;
    closed_ = true;
    for (const auto& [handle, channel] : channels_) {
        calls_.push_back([this, handle = handle, error] {
            if (callbacks_.onClosed) callbacks_.onClosed(handle, error);
        });
    }
    channels_.clear();
    streams_.clear();
    refused_.clear();
    calls_.push_back([this, error] {
        if (callbacks_.onDisconnected) callbacks_.onDisconnected(error);
    });
}

void DataTransport::onIncomingReset(uint16_t stream, double now) {
    ChannelHandle handle = 0;
    Channel* const channel = byStream(stream, handle);
    if (channel == nullptr) return;
    channel->inReset = true;
    if (channel->state != ChannelState::Closing) {
        calls_.push_back([this, handle] {
            if (callbacks_.onClosing) callbacks_.onClosing(handle);
        });
        startClosing(handle, *channel, now);
    } else if (channel->outReset) {
        finishClosing(handle);
    }
}

void DataTransport::onOutgoingReset(uint16_t stream) {
    refused_.erase(stream);
    ChannelHandle handle = 0;
    Channel* const channel = byStream(stream, handle);
    if (channel == nullptr || channel->state != ChannelState::Closing) return;
    channel->outReset = true;
    if (channel->inReset) finishClosing(handle);
}

void DataTransport::onControl(uint16_t stream, ByteSpan data, double now) {
    if (data.empty()) return;
    ChannelHandle handle = 0;
    Channel* const existing = byStream(stream, handle);
    if (data[0] == kControlAck) {
        if (existing != nullptr) existing->heard = true;
        return;
    }
    if (data[0] != kControlOpen || existing != nullptr) return;
    if (refused_.count(stream) != 0 || stream >= association_.outgoingStreams()) return;

    Channel channel;
    if (!readOpen(data, channel.init)) {
        refused_.insert(stream);
        association_.resetStream(stream, now);
        return;
    }
    channel.init.id = stream;
    channel.heard = true;
    channel.state = ChannelState::Open;
    handle = nextHandle_++;
    streams_[stream] = handle;
    association_.setWeight(stream, channel.init.priority);
    SctpSendOptions options;
    options.counted = false;
    association_.send(stream, kPpidControl, Buffer{kControlAck}, options, now);
    calls_.push_back([this, handle, init = channel.init] {
        if (callbacks_.onChannel) callbacks_.onChannel(handle, init);
    });
    channels_.emplace(handle, std::move(channel));
}

void DataTransport::onMessage(SctpEvent& event, double now) {
    if (event.ppid == kPpidControl) {
        onControl(event.stream, event.data, now);
        return;
    }
    const bool text = event.ppid == kPpidText || event.ppid == kPpidTextEmpty;
    if (!text && event.ppid != kPpidBinary && event.ppid != kPpidBinaryEmpty) return;
    ChannelHandle handle = 0;
    Channel* const channel = byStream(event.stream, handle);
    if (channel == nullptr) return;
    channel->heard = true;
    if (channel->state != ChannelState::Open) return;
    if (event.ppid == kPpidTextEmpty || event.ppid == kPpidBinaryEmpty) event.data.clear();
    calls_.push_back([this, handle, text, data = std::move(event.data)]() mutable {
        if (callbacks_.onMessage) callbacks_.onMessage(handle, text, std::move(data));
    });
}

void DataTransport::settle(double now) {
    if (settling_) return;
    settling_ = true;
    for (;;) {
        const std::vector<Buffer> packets = association_.takePackets();
        for (const Buffer& packet : packets) {
            if (callbacks_.sendPacket) callbacks_.sendPacket(packet);
        }

        std::vector<SctpEvent> events = association_.takeEvents();
        for (SctpEvent& event : events) {
            switch (event.type) {
                case SctpEvent::Type::Established: {
                    connected_ = true;
                    calls_.push_back([this] {
                        if (callbacks_.onConnected) callbacks_.onConnected();
                    });
                    std::vector<ChannelHandle> beyond;
                    for (auto& [handle, channel] : channels_) {
                        if (!channel.init.id || *channel.init.id >= association_.outgoingStreams()) {
                            beyond.push_back(handle);
                            continue;
                        }
                        open(handle, channel, now);
                        calls_.push_back([this, handle = handle] {
                            if (callbacks_.onOpen) callbacks_.onOpen(handle);
                        });
                    }
                    for (const ChannelHandle handle : beyond) finishClosing(handle);
                    break;
                }
                case SctpEvent::Type::Closed:
                    closeAll(event.error);
                    break;
                case SctpEvent::Type::Message:
                    onMessage(event, now);
                    break;
                case SctpEvent::Type::IncomingReset: {
                    std::vector<uint16_t> streams = std::move(event.streams);
                    if (streams.empty()) {
                        for (const auto& [stream, handle] : streams_) streams.push_back(stream);
                    }
                    for (const uint16_t stream : streams) onIncomingReset(stream, now);
                    break;
                }
                case SctpEvent::Type::OutgoingReset:
                    for (const uint16_t stream : event.streams) onOutgoingReset(stream);
                    break;
            }
        }

        for (const uint16_t stream : association_.takeDrained()) {
            ChannelHandle handle = 0;
            Channel* const channel = byStream(stream, handle);
            if (channel == nullptr) continue;
            const size_t left = association_.queued(stream);
            const bool fell = channel->lastBuffered > channel->lowThreshold && left <= channel->lowThreshold;
            channel->lastBuffered = left;
            if (!fell) continue;
            calls_.push_back([this, handle] {
                if (callbacks_.onBufferedAmountLow) callbacks_.onBufferedAmountLow(handle);
            });
        }

        if (!calls_.empty()) {
            const Call call = std::move(calls_.front());
            calls_.pop_front();
            call();
        } else if (packets.empty() && events.empty()) {
            break;
        }
    }
    settling_ = false;
}

}  // namespace bro::net::rtc
