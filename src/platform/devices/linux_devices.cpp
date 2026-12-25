// Linux: serial ports and HID devices as sysfs lists them, hidraw, and the
// watch on /dev that hears devices come and go.

#include "platform/devices/unix_device.h"

#include <linux/hidraw.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <thread>

namespace bro::platform::devices {

namespace {

namespace fs = std::filesystem;

std::string readLine(const fs::path& path) {
    std::ifstream in(path);
    std::string line;
    std::getline(in, line);
    return line;
}

int hexNumber(const std::string& s) {
    if (s.empty() || s.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos || s.size() > 8) return -1;
    return static_cast<int>(std::stoul(s, nullptr, 16));
}

// The USB device `path` is part of, or an empty path.
fs::path usbDevice(fs::path path) {
    std::error_code ec;
    for (; path.has_relative_path(); path = path.parent_path())
        if (fs::exists(path / "idVendor", ec)) return path;
    return {};
}

std::vector<fs::path> entries(const char* directory) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) out.push_back(it->path());
    std::sort(out.begin(), out.end());
    return out;
}

// The bytes of a report, without its id, by the descriptor.
size_t reportSize(const std::vector<HidCollection>& collections, std::vector<HidReport> HidCollection::*which, uint32_t id) {
    size_t bits = 0;
    for (const HidCollection& c : collections)
        for (const HidReport& r : c.*which)
            if (r.id == id)
                for (const HidItem& i : r.items) bits += static_cast<size_t>(i.size) * i.count;
    return std::min<size_t>((bits + 7) / 8, 4095);
}

class LinuxHid final : public Link {
public:
    LinuxHid(Fd fd, std::vector<HidCollection> collections, SinkPtr sink)
        : fd_(std::move(fd)), collections_(std::move(collections)), numbered_(hidReports(collections_).numbered),
          sink_(std::move(sink)), reader_([this] { read(); }) {}
    ~LinuxHid() override {
        stop_.set();
        reader_.join();
    }

    void cancel() override { cancel_.set(); }
    void resume() override { cancel_.reset(); }

    Reply run(const Request& r) override {
        Bytes report(1, static_cast<uint8_t>(r.a));
        report.insert(report.end(), r.bytes.begin(), r.bytes.end());
        Reply reply;
        switch (r.op) {
            case Op::Output: reply.failure = writeAll(fd_.get(), report, cancel_); return reply;
            case Op::Feature:
                if (::ioctl(fd_.get(), HIDIOCSFEATURE(report.size()), report.data()) < 0)
                    return failed("NetworkError", systemError("the report could not be sent", errno));
                return reply;
            case Op::GetFeature: {
                report.resize(1 + reportSize(collections_, &HidCollection::feature, r.a));
                const int n = ::ioctl(fd_.get(), HIDIOCGFEATURE(report.size()), report.data());
                if (n < 0) return failed("NetworkError", systemError("the report could not be read", errno));
                report.resize(std::min(report.size(), static_cast<size_t>(n)));
                if (r.a == 0 && !report.empty()) report.erase(report.begin());
                reply.bytes = std::move(report);
                return reply;
            }
            default: return unsupported();
        }
    }

private:
    void read() {
        Bytes buf(16384);
        while (waitFor(fd_.get(), POLLIN, stop_) == Waited::Ready) {
            const ssize_t n = ::read(fd_.get(), buf.data(), buf.size());
            if (n > 0) {
                // The id is there only when the device numbers its reports.
                const size_t skip = numbered_ ? 1 : 0;
                sink_->data(Packet{numbered_ ? buf[0] : 0u, Bytes(buf.begin() + skip, buf.begin() + n)});
            } else if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
                sink_->lost(networkError("the device has been lost"));
                return;
            }
        }
    }

    const Fd fd_;
    const std::vector<HidCollection> collections_;
    const bool numbered_;
    const SinkPtr sink_;
    const Flag stop_, cancel_;
    std::thread reader_;
};

class LinuxWatch final : public Watch {
public:
    explicit LinuxWatch(std::function<void()> changed)
        : changed_(std::move(changed)), fd_(::inotify_init1(IN_NONBLOCK | IN_CLOEXEC)), thread_([this] { listen(); }) {}
    ~LinuxWatch() override {
        stop_.set();
        thread_.join();
    }

private:
    // /dev/snd comes with the first sound card.
    void add() const {
        constexpr uint32_t kChanges = IN_CREATE | IN_DELETE | IN_ATTRIB;
        ::inotify_add_watch(fd_.get(), "/dev", kChanges);
        ::inotify_add_watch(fd_.get(), "/dev/snd", kChanges);
    }
    void listen() {
        if (!fd_) return;
        add();
        alignas(inotify_event) char buf[8192];
        while (waitFor(fd_.get(), POLLIN, stop_) == Waited::Ready) {
            bool ours = false;
            for (ssize_t n; (n = ::read(fd_.get(), buf, sizeof(buf))) > 0;) {
                for (ssize_t at = 0; at < n;) {
                    const auto* e = reinterpret_cast<const inotify_event*>(buf + at);
                    const std::string name = e->len ? e->name : "";
                    for (const char* start : {"tty", "hidraw", "midi", "seq", "snd", "controlC"})
                        ours = ours || name.rfind(start, 0) == 0;
                    at += static_cast<ssize_t>(sizeof(inotify_event) + e->len);
                }
            }
            if (!ours) continue;
            add();
            changed_();
        }
    }

    const std::function<void()> changed_;
    const Fd fd_;
    const Flag stop_;
    std::thread thread_;
};

}  // namespace

std::vector<DeviceInfo> listSerial() {
    std::vector<DeviceInfo> out;
    std::error_code ec;
    for (const fs::path& tty : entries("/sys/class/tty")) {
        const fs::path device = fs::canonical(tty / "device", ec);
        if (ec) continue;
        // The PC's four places for a UART, most of them empty.
        if (readLine(tty / "type") == "0" && fs::canonical(device / "driver", ec).filename() == "serial8250") continue;
        DeviceInfo d;
        d.kind = Kind::Serial;
        d.path = "/dev/" + tty.filename().string();
        if (!fs::exists(d.path, ec)) continue;
        const fs::path usb = usbDevice(device);
        if (usb.empty()) {
            d.id = "tty:" + tty.filename().string();
            d.name = tty.filename().string();
        } else {
            const std::string vendor = readLine(usb / "idVendor"), product = readLine(usb / "idProduct");
            const std::string serial = readLine(usb / "serial");
            d.vendorId = hexNumber(vendor);
            d.productId = hexNumber(product);
            d.manufacturer = readLine(usb / "manufacturer");
            d.name = readLine(usb / "product");
            if (d.name.empty()) d.name = tty.filename().string();
            d.group = usb.string();
            // Which of the device's ports, and without a serial number which socket.
            std::string part = device.lexically_relative(usb).string();
            if (!serial.empty() && part.find(':') != std::string::npos) part = part.substr(part.find(':'));
            // A converter's ttyUSB0 is named anew each time; its port number is not.
            const size_t name = part.find("/ttyUSB");
            if (name != std::string::npos) part = part.substr(0, name) + "/" + readLine(device / "port_number");
            d.id = "usb:" + vendor + ":" + product + ":" + (serial.empty() ? usb.filename().string() : serial) + ":" + part;
        }
        out.push_back(std::move(d));
    }
    return out;
}

std::vector<DeviceInfo> listHid() {
    std::vector<DeviceInfo> out;
    for (const fs::path& raw : entries("/sys/class/hidraw")) {
        std::ifstream uevent(raw / "device/uevent");
        std::map<std::string, std::string> is;
        for (std::string line; std::getline(uevent, line);)
            if (const size_t at = line.find('='); at != std::string::npos) is[line.substr(0, at)] = line.substr(at + 1);
        std::ifstream file(raw / "device/report_descriptor", std::ios::binary);
        const Bytes descriptor{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        // HID_ID=0003:0000046D:0000C52B
        std::istringstream ids(is["HID_ID"]);
        std::string bus, vendor, product;
        if (!std::getline(ids, bus, ':') || !std::getline(ids, vendor, ':') || !std::getline(ids, product)) continue;
        DeviceInfo d;
        d.kind = Kind::Hid;
        d.path = "/dev/" + raw.filename().string();
        d.name = is["HID_NAME"];
        d.vendorId = hexNumber(vendor);
        d.productId = hexNumber(product);
        const std::string &phys = is["HID_PHYS"], &unique = is["HID_UNIQ"];
        const size_t slash = phys.rfind('/');
        const std::string part = slash == std::string::npos ? "" : phys.substr(slash);
        const std::string whole = phys.substr(0, slash);
        d.group = is["HID_ID"] + ":" + (unique.empty() ? whole : unique);
        d.id = d.group + part;
        d.collections = parseHidDescriptor(descriptor.data(), descriptor.size());
        out.push_back(std::move(d));
    }
    return out;
}

std::unique_ptr<Link> openHid(const DeviceInfo& device, const SinkPtr& sink, Failure& why) {
    Fd fd(::open(device.path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC));
    if (!fd) {
        const int error = errno;
        why = openFailure(error);
        if (error == EACCES) why.message += " (" + device.path + " needs a udev rule)";
        return nullptr;
    }
    return std::make_unique<LinuxHid>(std::move(fd), device.collections, sink);
}

std::unique_ptr<Watch> watchDevices(std::function<void()> changed) {
    return std::make_unique<LinuxWatch>(std::move(changed));
}

}  // namespace bro::platform::devices
