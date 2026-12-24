// The Linux tray icon: a StatusNotifierItem with a com.canonical.dbusmenu menu, registered
// with whoever draws the tray (org.kde.StatusNotifierWatcher). It has a thread and a bus
// connection of its own, so the tray is answered whatever the main thread is at.

#include "platform/desktop_tray.h"

#include "broimage/decode.h"
#include "util/log.h"

#include <brodbus/brodbus.h>
#include <systemd/sd-bus.h>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <poll.h>
#include <string>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace bro::platform::desktop::tray_native {

namespace {

constexpr const char* kWatcher = "org.kde.StatusNotifierWatcher";
constexpr const char* kItem = "org.kde.StatusNotifierItem";
constexpr const char* kMenu = "com.canonical.dbusmenu";
constexpr const char* kItemPath = "/StatusNotifierItem";
constexpr const char* kMenuPath = "/MenuBar";
constexpr int kIconSize = 64;                  // px: as large as a tray draws one, at twice the scale
constexpr std::uint64_t kPatience = 3'000'000;  // µs for the tray to answer

// Whether anyone draws a tray.
bool watched(brodbus::Bus& bus) {
    bool there = false;
    bus.call_method("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
                    [](brodbus::Message& m) { m.append_string(kWatcher); },
                    [&](brodbus::Message& m) { m.read_bool(&there); }, nullptr, kPatience);
    return there;
}

struct Pixmap {
    int width = 0, height = 0;
    std::vector<std::uint8_t> argb;  // in network order
};

struct Line {   // of the menu; 0 is the menu itself
    TrayMenuItem item;
    std::vector<std::int32_t> below;
};

class Tray {
public:
    // Shows it, or what changed. False: the tray did not take it.
    bool show(const TrayConfig& config) {
        Pixmap icon = pixmapOf(config);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            next_ = config;
            nextIcon_ = std::move(icon);
        }
        if (thread_.joinable()) {
            if (alive_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                wake();
                return true;
            }
            stop();   // the bus has gone since
        }
        wake_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (wake_ < 0) return false;
        std::promise<bool> shown;
        std::promise<void> over;
        std::future<bool> answer = shown.get_future();
        alive_ = over.get_future();
        over_ = false;
        thread_ = std::thread([this, shown = std::move(shown), over = std::move(over)]() mutable {
            run(shown);
            over.set_value();
        });
        if (answer.get()) return true;
        stop();
        return false;
    }

    void stop() {
        if (!thread_.joinable()) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            over_ = true;
        }
        wake();
        thread_.join();
        ::close(wake_);
        wake_ = -1;
    }

    ~Tray() { stop(); }

private:
    void wake() {
        const std::uint64_t one = 1;
        [[maybe_unused]] const auto n = ::write(wake_, &one, sizeof one);
    }

    static Pixmap pixmapOf(const TrayConfig& c) {
        Pixmap p;
        const std::string& path = c.icon.empty() ? c.appIcon : c.icon;
        if (path.empty()) return p;
        broimage::ScaledDecodeOptions fit;
        fit.width = fit.height = kIconSize;
        broimage::Image img;
        std::string err;
        if (!broimage::decode_file_scaled(path, fit, img, &err)) {
            LOG_WARN("bro.window.setTray: could not load the icon '%s' (%s)", path.c_str(), err.c_str());
            return p;
        }
        p.width = img.width;
        p.height = img.height;
        p.argb.resize(img.pixels.size());
        for (std::size_t i = 0; i + 3 < img.pixels.size(); i += 4) {
            p.argb[i] = img.pixels[i + 3];
            for (std::size_t k = 0; k < 3; k++) p.argb[i + 1 + k] = img.pixels[i + k];
        }
        return p;
    }

    // What show() left, taken up. True when there was any.
    bool take() {
        std::optional<TrayConfig> next;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            next.swap(next_);
            if (next) icon_ = std::move(nextIcon_);
        }
        if (!next) return false;
        config_ = std::move(*next);
        lines_.assign(1, Line{});
        lines_[0].item.items = config_.menu;
        for (std::size_t i = 0; i < lines_.size(); i++) {
            const std::vector<TrayMenuItem> under = std::move(lines_[i].item.items);
            for (const TrayMenuItem& item : under) {
                lines_[i].below.push_back(static_cast<std::int32_t>(lines_.size()));
                lines_.push_back({item, {}});
            }
        }
        revision_++;
        return true;
    }

    bool enrol() {
        std::string err;
        const bool ok = bus_->call_method(kWatcher, "/StatusNotifierWatcher", kWatcher, "RegisterStatusNotifierItem",
                                          [&](brodbus::Message& m) { m.append_string(name_); }, nullptr, &err, kPatience);
        if (!ok) LOG_WARN("bro.window.setTray: the tray did not take the icon (%s)", err.c_str());
        return ok;
    }

    void run(std::promise<bool>& shown) {
        take();
        std::string err;
        bus_ = brodbus::Bus::open_user(&err);
        brodbus::Slot item, menu, owner;
        const auto fail = [&] { owner.reset(); item.reset(); menu.reset(); bus_.reset(); shown.set_value(false); };
        if (!bus_ || !watched(*bus_)) return fail();
        sd_bus_slot *itemSlot = nullptr, *menuSlot = nullptr;
        if (sd_bus_add_object_vtable(bus_->raw(), &itemSlot, kItemPath, kItem, itemTable(), this) < 0 ||
            sd_bus_add_object_vtable(bus_->raw(), &menuSlot, kMenuPath, kMenu, menuTable(), this) < 0) {
            item.reset(itemSlot);
            menu.reset(menuSlot);
            return fail();
        }
        item.reset(itemSlot);
        menu.reset(menuSlot);
        name_ = "org.kde.StatusNotifierItem-" + std::to_string(::getpid()) + "-1";
        // (In a sandbox the name may not be had: the connection's own does as well.)
        if (!bus_->request_name(name_)) name_ = bus_->unique_name();
        // The tray may start again; whoever draws it then is told anew.
        owner = bus_->add_match(std::string("type='signal',sender='org.freedesktop.DBus',member='NameOwnerChanged',arg0='") + kWatcher + "'",
                                brodbus::Bus::SignalCallback([this](brodbus::Message& m) {
                                    std::string name, was, now;
                                    if (m.read_string(&name) && m.read_string(&was) && m.read_string(&now) && !now.empty()) again_ = true;
                                }));
        if (!enrol()) return fail();
        shown.set_value(true);

        for (;;) {
            int r = 0;
            while ((r = bus_->process()) > 0) {}
            if (r < 0) break;
            if (std::exchange(again_, false)) enrol();
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (over_) break;
            }
            if (take()) {
                for (const char* what : {"NewIcon", "NewToolTip", "NewTitle"}) bus_->emit_signal(kItemPath, kItem, what);
                bus_->emit_signal(kMenuPath, kMenu, "LayoutUpdated", [this](brodbus::Message& m) {
                    m.append_uint32(revision_);
                    m.append_int32(0);
                });
                continue;
            }
            std::uint64_t until = UINT64_MAX;
            sd_bus_get_timeout(bus_->raw(), &until);
            if (until == 0) continue;
            pollfd fds[2] = {{bus_->get_fd(), static_cast<short>(sd_bus_get_events(bus_->raw())), 0}, {wake_, POLLIN, 0}};
            ::poll(fds, 2, -1);   // (nothing is left waiting for an answer, so nothing times out)
            std::uint64_t n = 0;
            if (fds[1].revents) [[maybe_unused]] const auto got = ::read(wake_, &n, sizeof n);
        }
        owner.reset();
        item.reset();
        menu.reset();
        bus_->flush();
        bus_.reset();
    }

    // ---- the icon

    static Tray& self(void* p) { return *static_cast<Tray*>(p); }

    static int appendPixmaps(sd_bus_message* m, const Pixmap& p) {
        int r = sd_bus_message_open_container(m, 'a', "(iiay)");
        if (r >= 0 && p.width > 0) {
            r = sd_bus_message_open_container(m, 'r', "iiay");
            if (r >= 0) r = sd_bus_message_append(m, "ii", p.width, p.height);
            if (r >= 0) r = sd_bus_message_append_array(m, 'y', p.argb.data(), p.argb.size());
            if (r >= 0) r = sd_bus_message_close_container(m);
        }
        return r < 0 ? r : sd_bus_message_close_container(m);
    }

    static int itemGet(sd_bus*, const char*, const char*, const char* name, sd_bus_message* reply, void* data, sd_bus_error*) {
        Tray& t = self(data);
        const std::string what = name;
        const std::string& title = t.config_.appName.empty() ? t.config_.tooltip : t.config_.appName;
        const auto text = [&](const std::string& s) { return sd_bus_message_append(reply, "s", s.c_str()); };
        if (what == "Category") return text("ApplicationStatus");
        if (what == "Id") return text(t.config_.appId.empty() ? "bro" : t.config_.appId);
        if (what == "Title") return text(title);
        if (what == "Status") return text("Active");
        if (what == "WindowId") return sd_bus_message_append(reply, "i", 0);
        // (With no picture of its own, the one every theme has for a program.)
        if (what == "IconName") return text(t.icon_.width > 0 ? "" : "application-x-executable");
        if (what == "IconPixmap") return appendPixmaps(reply, t.icon_);
        if (what == "OverlayIconPixmap" || what == "AttentionIconPixmap") return appendPixmaps(reply, {});
        if (what == "ItemIsMenu") return sd_bus_message_append(reply, "b", 0);
        if (what == "Menu") return sd_bus_message_append(reply, "o", kMenuPath);
        if (what == "ToolTip") {
            int r = sd_bus_message_open_container(reply, 'r', "sa(iiay)ss");
            if (r >= 0) r = text("");
            if (r >= 0) r = appendPixmaps(reply, {});
            if (r >= 0) r = text(t.config_.tooltip.empty() ? title : t.config_.tooltip);
            if (r >= 0) r = text("");
            return r < 0 ? r : sd_bus_message_close_container(reply);
        }
        return text("");
    }

    static int activate(sd_bus_message* m, void*, sd_bus_error*) {
        queueTrayClick("");
        return sd_bus_reply_method_return(m, "");
    }
    static int nothing(sd_bus_message* m, void*, sd_bus_error*) { return sd_bus_reply_method_return(m, ""); }

    static const sd_bus_vtable* itemTable() {
        static const sd_bus_vtable table[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("Category", "s", itemGet, 0, 0),
            SD_BUS_PROPERTY("Id", "s", itemGet, 0, 0),
            SD_BUS_PROPERTY("Title", "s", itemGet, 0, 0),
            SD_BUS_PROPERTY("Status", "s", itemGet, 0, 0),
            SD_BUS_PROPERTY("WindowId", "i", itemGet, 0, 0),
            SD_BUS_PROPERTY("IconName", "s", itemGet, 0, 0),
            SD_BUS_PROPERTY("IconPixmap", "a(iiay)", itemGet, 0, 0),
            SD_BUS_PROPERTY("IconThemePath", "s", itemGet, 0, 0),
            SD_BUS_PROPERTY("OverlayIconName", "s", itemGet, 0, 0),
            SD_BUS_PROPERTY("OverlayIconPixmap", "a(iiay)", itemGet, 0, 0),
            SD_BUS_PROPERTY("AttentionIconName", "s", itemGet, 0, 0),
            SD_BUS_PROPERTY("AttentionIconPixmap", "a(iiay)", itemGet, 0, 0),
            SD_BUS_PROPERTY("AttentionMovieName", "s", itemGet, 0, 0),
            SD_BUS_PROPERTY("ToolTip", "(sa(iiay)ss)", itemGet, 0, 0),
            SD_BUS_PROPERTY("ItemIsMenu", "b", itemGet, 0, 0),
            SD_BUS_PROPERTY("Menu", "o", itemGet, 0, 0),
            SD_BUS_METHOD("Activate", "ii", "", activate, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("SecondaryActivate", "ii", "", nothing, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("ContextMenu", "ii", "", nothing, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("Scroll", "is", "", nothing, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_SIGNAL("NewTitle", "", 0),
            SD_BUS_SIGNAL("NewIcon", "", 0),
            SD_BUS_SIGNAL("NewAttentionIcon", "", 0),
            SD_BUS_SIGNAL("NewOverlayIcon", "", 0),
            SD_BUS_SIGNAL("NewToolTip", "", 0),
            SD_BUS_SIGNAL("NewStatus", "s", 0),
            SD_BUS_VTABLE_END,
        };
        return table;
    }

    // ---- the menu

    const Line* line(std::int32_t id) const {
        return id >= 0 && static_cast<std::size_t>(id) < lines_.size() ? &lines_[static_cast<std::size_t>(id)] : nullptr;
    }

    // Each property of a line that is not as everyone takes it to be: put(name, signature, value).
    template <class Put>
    int properties(std::int32_t id, const Put& put) const {
        const Line& l = *line(id);
        int r = 0;
        if (id != 0 && l.item.separator) return put("type", "s", "separator");
        if (id != 0) {
            std::string label;
            for (char c : l.item.label) label += c == '_' ? "__" : std::string(1, c);   // (one alone underlines the next letter)
            r = put("label", "s", label.c_str());
            if (r >= 0 && !l.item.enabled) r = put("enabled", "b", 0);
            if (r >= 0 && l.item.checked) {
                r = put("toggle-type", "s", "checkmark");
                if (r >= 0) r = put("toggle-state", "i", 1);
            }
        }
        if (r >= 0 && (id == 0 || !l.below.empty())) r = put("children-display", "s", "submenu");
        return r;
    }

    int appendProperties(sd_bus_message* m, std::int32_t id) const {
        int r = sd_bus_message_open_container(m, 'a', "{sv}");
        if (r >= 0) r = properties(id, [&](const char* name, const char* type, auto value) { return sd_bus_message_append(m, "{sv}", name, type, value); });
        return r < 0 ? r : sd_bus_message_close_container(m);
    }

    int appendLayout(sd_bus_message* m, std::int32_t id, int depth) const {
        int r = sd_bus_message_open_container(m, 'r', "ia{sv}av");
        if (r >= 0) r = sd_bus_message_append(m, "i", id);
        if (r >= 0) r = appendProperties(m, id);
        if (r >= 0) r = sd_bus_message_open_container(m, 'a', "v");
        if (depth != 0)
            for (std::int32_t below : line(id)->below) {
                if (r >= 0) r = sd_bus_message_open_container(m, 'v', "(ia{sv}av)");
                if (r >= 0) r = appendLayout(m, below, depth < 0 ? depth : depth - 1);
                if (r >= 0) r = sd_bus_message_close_container(m);
            }
        if (r >= 0) r = sd_bus_message_close_container(m);
        return r < 0 ? r : sd_bus_message_close_container(m);
    }

    template <class Fill>
    static int answer(sd_bus_message* call, const Fill& fill) {
        sd_bus_message* reply = nullptr;
        int r = sd_bus_message_new_method_return(call, &reply);
        if (r >= 0) r = fill(reply);
        if (r >= 0) r = sd_bus_send(nullptr, reply, nullptr);
        sd_bus_message_unref(reply);
        return r;
    }

    static int noSuch(sd_bus_error* e) { return sd_bus_error_set(e, SD_BUS_ERROR_INVALID_ARGS, "no such menu item"); }

    static int getLayout(sd_bus_message* m, void* data, sd_bus_error* e) {
        const Tray& t = self(data);
        std::int32_t id = 0, depth = 0;
        if (const int r = sd_bus_message_read(m, "ii", &id, &depth); r < 0) return r;
        if (!t.line(id)) return noSuch(e);
        return answer(m, [&](sd_bus_message* reply) {
            const int r = sd_bus_message_append(reply, "u", t.revision_);
            return r < 0 ? r : t.appendLayout(reply, id, depth);
        });
    }

    static int getGroup(sd_bus_message* m, void* data, sd_bus_error*) {
        const Tray& t = self(data);
        std::vector<std::int32_t> ids;
        int r = sd_bus_message_enter_container(m, 'a', "i");
        for (std::int32_t id = 0; r >= 0 && (r = sd_bus_message_read(m, "i", &id)) > 0;) ids.push_back(id);
        if (r < 0) return r;
        if (ids.empty()) for (std::size_t i = 0; i < t.lines_.size(); i++) ids.push_back(static_cast<std::int32_t>(i));   // (none named: all)
        return answer(m, [&](sd_bus_message* reply) {
            int x = sd_bus_message_open_container(reply, 'a', "(ia{sv})");
            for (std::int32_t id : ids) {
                if (!t.line(id)) continue;
                if (x >= 0) x = sd_bus_message_open_container(reply, 'r', "ia{sv}");
                if (x >= 0) x = sd_bus_message_append(reply, "i", id);
                if (x >= 0) x = t.appendProperties(reply, id);
                if (x >= 0) x = sd_bus_message_close_container(reply);
            }
            return x < 0 ? x : sd_bus_message_close_container(reply);
        });
    }

    static int getProperty(sd_bus_message* m, void* data, sd_bus_error* e) {
        const Tray& t = self(data);
        std::int32_t id = 0;
        const char* name = nullptr;
        if (const int r = sd_bus_message_read(m, "is", &id, &name); r < 0) return r;
        if (!t.line(id)) return noSuch(e);
        bool found = false;
        const int r = answer(m, [&](sd_bus_message* reply) {
            const int x = t.properties(id, [&](const char* its, const char* type, auto value) {
                if (std::strcmp(its, name) != 0) return 0;
                found = true;
                return sd_bus_message_append(reply, "v", type, value);
            });
            return x < 0 || found ? x : -ENOENT;
        });
        return found ? r : sd_bus_error_set(e, SD_BUS_ERROR_INVALID_ARGS, "no such property");
    }

    // One event: chosen or not. False when there is no such line.
    bool event(std::int32_t id, const char* what) const {
        const Line* l = line(id);
        if (!l) return false;
        if (std::strcmp(what, "clicked") == 0 && id != 0 && l->item.enabled && !l->item.separator && l->below.empty()) queueTrayClick(l->item.id);
        return true;
    }

    static int gotEvent(sd_bus_message* m, void* data, sd_bus_error* e) {
        std::int32_t id = 0;
        const char* what = nullptr;
        if (const int r = sd_bus_message_read(m, "is", &id, &what); r < 0) return r;
        return self(data).event(id, what) ? sd_bus_reply_method_return(m, "") : noSuch(e);
    }

    static int gotEvents(sd_bus_message* m, void* data, sd_bus_error*) {
        std::vector<std::int32_t> unknown;
        int r = sd_bus_message_enter_container(m, 'a', "(isvu)");
        while (r >= 0 && (r = sd_bus_message_enter_container(m, 'r', "isvu")) > 0) {
            std::int32_t id = 0;
            const char* what = nullptr;
            r = sd_bus_message_read(m, "is", &id, &what);
            if (r >= 0 && !self(data).event(id, what)) unknown.push_back(id);
            if (r >= 0) r = sd_bus_message_skip(m, "vu");
            if (r >= 0) r = sd_bus_message_exit_container(m);
        }
        if (r < 0) return r;
        return answer(m, [&](sd_bus_message* reply) { return sd_bus_message_append_array(reply, 'i', unknown.data(), unknown.size() * sizeof(std::int32_t)); });
    }

    // (The menu is always as it should be: nothing to bring up to date first.)
    static int aboutToShow(sd_bus_message* m, void*, sd_bus_error*) { return sd_bus_reply_method_return(m, "b", 0); }
    static int aboutToShowAll(sd_bus_message* m, void*, sd_bus_error*) { return sd_bus_reply_method_return(m, "aiai", 0, 0); }

    static int menuGet(sd_bus*, const char*, const char*, const char* name, sd_bus_message* reply, void*, sd_bus_error*) {
        const std::string what = name;
        if (what == "Version") return sd_bus_message_append(reply, "u", 3u);
        if (what == "IconThemePath") return sd_bus_message_append(reply, "as", 0);
        return sd_bus_message_append(reply, "s", what == "Status" ? "normal" : "ltr");
    }

    static const sd_bus_vtable* menuTable() {
        static const sd_bus_vtable table[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("Version", "u", menuGet, 0, 0),
            SD_BUS_PROPERTY("TextDirection", "s", menuGet, 0, 0),
            SD_BUS_PROPERTY("Status", "s", menuGet, 0, 0),
            SD_BUS_PROPERTY("IconThemePath", "as", menuGet, 0, 0),
            SD_BUS_METHOD("GetLayout", "iias", "u(ia{sv}av)", getLayout, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("GetGroupProperties", "aias", "a(ia{sv})", getGroup, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("GetProperty", "is", "v", getProperty, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("Event", "isvu", "", gotEvent, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("EventGroup", "a(isvu)", "ai", gotEvents, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("AboutToShow", "i", "b", aboutToShow, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("AboutToShowGroup", "ai", "aiai", aboutToShowAll, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_SIGNAL("ItemsPropertiesUpdated", "a(ia{sv})a(ias)", 0),
            SD_BUS_SIGNAL("LayoutUpdated", "ui", 0),
            SD_BUS_SIGNAL("ItemActivationRequested", "iu", 0),
            SD_BUS_VTABLE_END,
        };
        return table;
    }

    std::mutex mutex_;   // next_, nextIcon_, over_
    std::optional<TrayConfig> next_;
    Pixmap nextIcon_;
    bool over_ = false;
    int wake_ = -1;
    std::thread thread_;
    std::future<void> alive_;   // ready once the thread is done

    // The thread's own.
    std::unique_ptr<brodbus::Bus> bus_;
    std::string name_;
    TrayConfig config_;
    Pixmap icon_;
    std::vector<Line> lines_;
    std::uint32_t revision_ = 0;
    bool again_ = false;
};

Tray g_tray;

}  // namespace

bool available() {
    const auto bus = brodbus::Bus::open_user();
    return bus && watched(*bus);
}

bool show(const TrayConfig& config) { return g_tray.show(config); }
void hide() { g_tray.stop(); }

}  // namespace bro::platform::desktop::tray_native
