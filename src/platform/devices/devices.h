#pragma once

// Hardware a program talks to: serial ports, HID devices, MIDI ports and
// Bluetooth LE devices (docs/devices-api.js).
//
//   devices.h            the types, and the Hub the host layer calls
//   hub.cpp              connections, their threads, hot-plug
//   loopback.{h,cpp}     devices a program makes
//   hid_descriptor.cpp   HID report descriptors, and what of them is withheld
//   backend.h            what each system provides, in win_*, unix_*, linux_*, mac_*
//
// Threads: the Hub's calls return at once. Listing and scanning run on the
// Hub's own thread, and each open device has a thread that opens it, does what
// it is asked in order, and closes it. What comes back is queued as Events,
// which the main thread takes once a frame; each wakes the main loop.

#include <bitset>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace bro::platform::devices {

using Bytes = std::vector<uint8_t>;
using Clock = std::chrono::steady_clock;

enum class Kind : uint8_t { Serial, Hid, MidiIn, MidiOut, Bluetooth };
inline constexpr size_t kKinds = 5;
const char* kindName(Kind kind);  // "serial", "hid", "midi-in", "midi-out", "bluetooth"
bool parseKind(std::string_view name, Kind& out);

/// Why something failed: a DOMException's name and message. None when `name` is empty.
struct Failure {
    std::string name, message;
    explicit operator bool() const { return !name.empty(); }
};

// ---- HID reports --------------------------------------------------------------

struct HidItem {
    uint32_t flags = 0;               // the main item's data bits (HID 1.11, 6.2.2.5)
    std::vector<uint32_t> usages;     // page << 16 | usage
    bool range = false;
    uint32_t usageMin = 0, usageMax = 0;
    uint32_t size = 0, count = 0;
    int32_t logicalMin = 0, logicalMax = 0, physicalMin = 0, physicalMax = 0;
    uint32_t unit = 0;
    int unitExponent = 0;
};
struct HidReport {
    uint8_t id = 0;
    std::vector<HidItem> items;
};
struct HidCollection {
    uint16_t page = 0, usage = 0;
    uint8_t type = 0;
    std::vector<HidCollection> children;
    std::vector<HidReport> input, output, feature;
};

// ---- GATT ---------------------------------------------------------------------

struct GattDescriptor {
    uint32_t handle = 0;  // the connection's own number for it
    std::string uuid;
    Bytes value;          // a loopback's
};
struct GattCharacteristic {
    uint32_t handle = 0;
    std::string uuid;
    uint32_t properties = 0;  // Bluetooth Core 3.G.3.3.1.1, extended ones from bit 8
    std::vector<GattDescriptor> descriptors;
    Bytes value;
};
struct GattService {
    std::string uuid;
    bool primary = true;
    std::vector<GattCharacteristic> characteristics;
};
std::string gattJson(const std::vector<GattService>& services);

// ---- devices ------------------------------------------------------------------

struct DeviceInfo {
    Kind kind = Kind::Serial;
    std::string id;     // the same for the same device from run to run, where the system can tell
    std::string path;   // what the backend opens
    std::string group;  // the same for every interface of one physical device; may be ""
    std::string name, manufacturer, version;
    int vendorId = -1, productId = -1;
    std::vector<HidCollection> collections;
    // An advertisement's.
    std::vector<std::string> services;
    std::map<uint16_t, Bytes> manufacturerData;
    std::map<std::string, Bytes> serviceData;
    int rssi = 0;
    // The client that made it (a loopback); 0 for the system's.
    uint64_t owner = 0;
};
std::string deviceJson(const DeviceInfo& device);
std::string devicesJson(const std::vector<DeviceInfo>& devices);

struct OpenOptions {
    uint32_t baudRate = 9600;
    uint8_t dataBits = 8, stopBits = 1;
    char parity = 'n';  // 'n', 'e' or 'o'
    bool rtscts = false;
    size_t bufferSize = 255;
};

enum class Op : uint8_t {
    Write,        // bytes: to a serial port, or one MIDI message
    Drain,        // until a serial port has sent what it was given
    Discard,      // a: 1 what was received, 2 what waits to be sent
    SetSignals,   // a: which, b: their values (kSignal*)
    GetSignals,   // number: kSignal*
    Output,       // a: report id, bytes
    Feature,      // a: report id, bytes
    GetFeature,   // a: report id
    Discover,     // text: gattJson
    ReadValue,    // a: handle
    WriteValue,   // a: handle, bytes, b: kWrite*
    Subscribe,    // a: handle
    Unsubscribe,  // a: handle
};
inline constexpr uint32_t kSignalDtr = 1, kSignalRts = 2, kSignalBreak = 4;
inline constexpr uint32_t kSignalCts = 1, kSignalDsr = 2, kSignalDcd = 4, kSignalRi = 8;
inline constexpr uint32_t kWriteEither = 0, kWriteWithResponse = 1, kWriteWithoutResponse = 2;

struct Request {
    Op op = Op::Write;
    uint32_t a = 0, b = 0;
    Bytes bytes;
};
struct Reply {
    Failure failure;
    uint32_t number = 0;
    std::string text;
    Bytes bytes;
};

struct Packet {
    uint32_t a = 0;  // a report id, or a characteristic's handle
    Bytes bytes;
    Clock::time_point at = Clock::now();
};

/// Where an open device's input goes. Any thread.
class Sink {
public:
    virtual ~Sink() = default;
    /// False once the device is being closed. A serial port's waits while its
    /// buffer is full, unless `mayWait` is false.
    virtual bool data(Packet packet, bool mayWait = true) = 0;
    /// Something was lost and the device goes on (a serial port's framing or
    /// parity error, an overrun, a break).
    virtual void trouble(Failure failure) = 0;
    /// The device is gone.
    virtual void lost(Failure failure) = 0;
};
using SinkPtr = std::shared_ptr<Sink>;

/// An open device. Made, used and destroyed on its connection's thread;
/// destroying it ends any thread of its own.
class Link {
public:
    virtual ~Link() = default;
    virtual Reply run(const Request& request) = 0;
    /// Any thread, while run() is in progress: have it return soon.
    virtual void cancel() {}
    /// After such a run() has returned.
    virtual void resume() {}
};

struct LoopbackSetup {
    std::string name = "Loopback";
    std::vector<Kind> kinds;  // both MIDI kinds for a MIDI device
    int vendorId = -1, productId = -1;
    bool echo = true;         // what is written comes back
    Bytes descriptor;         // a HID device's
    std::vector<GattService> services;
};

struct Event {
    enum class What : uint8_t {
        Reply,     // target: the request
        Data,      // target: the connection
        Trouble,   // target: the connection; reply.failure
        Lost,      // target: the connection; reply.failure
        Added,     // reply.text: the device
        Removed,   // reply.text: the device
        Found,     // reply.text: the device, by a scan
        Loopback,  // target: the loopback; reply.text what was done to it, packet with what
    };
    What what = What::Reply;
    uint64_t client = 0;
    uint32_t target = 0;
    Reply reply;
    Packet packet;
};

/// The process's devices. `client` is who asks (a compartment): it hears only
/// its own replies and sees no other's loopbacks. Main thread, but for wake-ups.
class Hub {
public:
    static Hub& get();

    // Answered by a Reply for `request`.
    void list(uint64_t client, uint32_t request, Kind kind);  // text: devicesJson
    void bluetoothAvailable(uint64_t client, uint32_t request);  // number: 0 or 1
    void startScan(uint64_t client, uint32_t request);
    void stopScan(uint64_t client);
    /// Added and Removed events for `kind` from now on.
    void watch(uint64_t client, Kind kind);

    /// The connection's number; the Reply says whether it opened.
    uint32_t open(uint64_t client, uint32_t request, Kind kind, const std::string& id, const OpenOptions& options);
    void run(uint64_t client, uint32_t connection, uint32_t request, Request what, double delayMs = 0);
    /// A serial port's next bytes, as soon as there are any: one Data event.
    void want(uint64_t client, uint32_t connection);
    /// Fail what waits to be run and cut short what runs.
    void drop(uint64_t client, uint32_t connection);
    void close(uint64_t client, uint32_t connection, uint32_t request);

    uint32_t makeLoopback(uint64_t client, LoopbackSetup setup, std::vector<std::string>& ids);
    /// Bytes from the device: `a` is a report id or a characteristic's handle.
    /// False when nothing has it open (or subscribed).
    bool loopbackSend(uint64_t client, uint32_t loopback, uint32_t a, Bytes bytes);
    void loopbackSignals(uint64_t client, uint32_t loopback, uint32_t signals);
    void loopbackPlug(uint64_t client, uint32_t loopback, bool in);
    void loopbackRemove(uint64_t client, uint32_t loopback);

    /// Which clients have a device of `kind` open.
    std::vector<uint64_t> clientsWith(Kind kind);
    /// Close `client`'s devices of `kind`, each with Lost(`why`).
    void revoke(uint64_t client, Kind kind, const Failure& why);
    /// Everything of `client`'s goes: its page did.
    void dropClient(uint64_t client);

    std::vector<Event> take();
    /// Close everything and wait for every thread.
    void shutdown();

private:
    struct Impl;
    Hub();
    ~Hub();
    std::unique_ptr<Impl> impl_;
};

// ---- HID descriptors (hid_descriptor.cpp) ---------------------------------------

/// The top-level collections of a report descriptor.
std::vector<HidCollection> parseHidDescriptor(const uint8_t* data, size_t size);
/// Take out the collections no program is shown: keyboards, keypads, mice and
/// system controls, which are the user's own input, and security keys.
void withholdProtected(std::vector<HidCollection>& collections);
/// The report ids a program may use, by what `collections` holds.
struct HidReports {
    std::bitset<256> input, output, feature;
    bool numbered = false;
};
HidReports hidReports(const std::vector<HidCollection>& collections);

}  // namespace bro::platform::devices
