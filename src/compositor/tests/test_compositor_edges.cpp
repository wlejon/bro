// Native edge-case tests for WaylandCompositor:
// 1. Multi-output placement & per-layer monitorId attribution + presentation feedback
// 2. Unsealed wl_shm compositing & truncated SHM memfd safety (no SIGBUS)
// 3. Abrupt client disconnect (SIGKILL) mid-lease & retired-image cleanup

#include "compositor/tests/test_clients.h"
#include "compositor/wayland_compositor.h"
#include "render/layer_source.h"
#include "render/ui_layer.h"

#include <include/core/SkPixmap.h>

#include <algorithm>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <variant>
#include <vector>

using namespace bro;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        if (!(cond)) {                                                               \
            std::cerr << "  FAIL: " #cond " (line " << __LINE__ << ")" << std::endl; \
            ++gFailures;                                                             \
        }                                                                            \
    } while (0)

struct ChildProcess {
    pid_t pid = -1;
    int pipeOut = -1;
    int pipeIn = -1;

    ~ChildProcess() { terminate(SIGTERM); }

    ChildProcess() = default;
    ChildProcess(const ChildProcess&) = delete;
    ChildProcess& operator=(const ChildProcess&) = delete;
    ChildProcess(ChildProcess&& o) noexcept : pid(o.pid), pipeOut(o.pipeOut), pipeIn(o.pipeIn) {
        o.pid = -1;
        o.pipeOut = -1;
        o.pipeIn = -1;
    }
    ChildProcess& operator=(ChildProcess&& o) noexcept {
        if (this != &o) {
            terminate(SIGTERM);
            pid = o.pid;
            pipeOut = o.pipeOut;
            pipeIn = o.pipeIn;
            o.pid = -1;
            o.pipeOut = -1;
            o.pipeIn = -1;
        }
        return *this;
    }

    void terminate(int sig = SIGTERM) {
        if (pid > 0) {
            ::kill(pid, sig);
            int status = 0;
            ::waitpid(pid, &status, 0);
            pid = -1;
        }
        if (pipeOut >= 0) {
            ::close(pipeOut);
            pipeOut = -1;
        }
        if (pipeIn >= 0) {
            ::close(pipeIn);
            pipeIn = -1;
        }
    }

    bool waitLine(const std::string& expected, int timeoutMs = 4000) {
        if (pipeOut < 0) return false;
        std::string line;
        int remaining = timeoutMs;
        while (remaining > 0) {
            struct pollfd pfd{};
            pfd.fd = pipeOut;
            pfd.events = POLLIN;
            int ret = ::poll(&pfd, 1, 50);
            if (ret > 0 && (pfd.revents & POLLIN)) {
                char ch = 0;
                while (::read(pipeOut, &ch, 1) == 1) {
                    if (ch == '\n') {
                        if (line.find(expected) != std::string::npos) return true;
                        line.clear();
                    } else {
                        line += ch;
                    }
                }
            }
            remaining -= 50;
        }
        return false;
    }
};

ChildProcess spawnClient(const std::string& binary, const std::vector<std::string>& args, const std::string& sock) {
    ChildProcess cp;
    int p[2], in[2];
    if (::pipe2(p, O_CLOEXEC) != 0) return cp;
    if (::pipe2(in, O_CLOEXEC) != 0) {
        ::close(p[0]);
        ::close(p[1]);
        return cp;
    }
    pid_t pid = ::fork();
    if (pid == 0) {
        ::dup2(p[1], STDOUT_FILENO);
        ::dup2(in[0], STDIN_FILENO);
        ::setenv("WAYLAND_DISPLAY", sock.c_str(), 1);
        std::vector<char*> cargs;
        cargs.push_back(const_cast<char*>(binary.c_str()));
        for (const auto& a : args) cargs.push_back(const_cast<char*>(a.c_str()));
        cargs.push_back(nullptr);
        ::execv(binary.c_str(), cargs.data());
        _exit(127);
    }
    ::close(p[1]);
    ::close(in[0]);
    cp.pid = pid;
    cp.pipeOut = p[0];
    cp.pipeIn = in[1];
    return cp;
}

uint64_t waitNewWindow(compositor::WaylandCompositor& comp, const std::vector<uint64_t>& known) {
    for (int retry = 0; retry < 80; ++retry) {
        comp.pollEvents();
        for (uint64_t id : comp.windows()) {
            if (std::find(known.begin(), known.end(), id) == known.end()) return id;
        }
        ::usleep(20000);
    }
    return 0;
}

}  // namespace

int main() {
    std::cout << "=== bro_compositor_edges_test: Multi-output, SHM Truncation & Mid-Lease Disconnect ===" << std::endl;

#if !BRO_HAVE_WAYLAND_SERVER
    std::cout << "SKIP (77): needs brocompositor's Wayland server (Linux, wlroots 0.18)" << std::endl;
    return 77;
#else
    const std::string clientBin = bro::compositor::test::findTestClient("bc_wl_client");
    if (clientBin.empty()) {
        std::cout << "SKIP (77): bc_wl_client binary not found" << std::endl;
        return 77;
    }

    compositor::WaylandCompositor comp;
    compositor::CompositorConfig cfg;
    cfg.headless = true;
    cfg.xwayland = false;
    cfg.width = 1024;
    cfg.height = 768;
    std::string err;
    if (!comp.init(cfg, &err)) {
        std::cout << "SKIP (77): WaylandCompositor::init failed: " << err << std::endl;
        return 77;
    }
    CHECK(comp.isRunning());
    const std::string sock = comp.socketName();
    CHECK(!sock.empty());

    // -------------------------------------------------------------------------
    // 1. Multi-output setup & per-layer monitorId attribution + presentation
    // -------------------------------------------------------------------------
    std::cout << "[case 1] Multi-output placement & per-layer monitorId..." << std::endl;
    const auto initialMons = comp.monitors();
    CHECK(initialMons.size() == 1);
    const uint32_t mon1 = initialMons.empty() ? 0u : static_cast<uint32_t>(initialMons[0].id);
    CHECK(mon1 != 0);

    const uint32_t mon2 = comp.addOutput(1280, 720);
    CHECK(mon2 != 0 && mon2 != mon1);
    CHECK(comp.configureOutput(mon1, 1.0f, 0, 0));
    CHECK(comp.configureOutput(mon2, 1.0f, 1024, 0));
    comp.pollEvents();
    const auto mons = comp.monitors();
    CHECK(mons.size() == 2);
    brocompositor::Rect mon1Bounds{}, mon2Bounds{};
    for (const auto& m : mons) {
        if (m.id == mon1) mon1Bounds = m.bounds;
        if (m.id == mon2) mon2Bounds = m.bounds;
    }
    CHECK(mon1Bounds.width == 1024 && mon2Bounds.width == 1280);

    // Spawn two wl_shm clients (unsealed memfds -> exercises safe pread path too).
    ChildProcess leftClient =
        spawnClient(clientBin, {"--app-id", "left-win", "--size", "200x150", "--color", "FF112233"}, sock);
    CHECK(leftClient.pid > 0);
    CHECK(leftClient.waitLine("ready", 4000));
    const uint64_t leftWin = waitNewWindow(comp, {});
    CHECK(leftWin != 0);

    ChildProcess rightClient =
        spawnClient(clientBin, {"--app-id", "right-win", "--size", "200x150", "--color", "FF445566"}, sock);
    CHECK(rightClient.pid > 0);
    CHECK(rightClient.waitLine("ready", 4000));
    const uint64_t rightWin = waitNewWindow(comp, {leftWin});
    CHECK(rightWin != 0);

    // Wait until both windows are mapped and have committed buffers, then place
    // each window onto its target output.
    std::vector<render::UILayer> layers;
    std::vector<compositor::LeasedSurfaceFrame> leased;
    for (int retry = 0; retry < 60; ++retry) {
        comp.pollEvents();
        layers.clear();
        leased = comp.acquireClientLayers(layers);
        const bool ready = leased.size() == 2 && layers.size() == 2;
        comp.releaseClientLayers(leased);
        leased.clear();
        if (ready) break;
        ::usleep(20000);
    }

    const int leftTargetX = mon1Bounds.x + 100;
    const int leftTargetY = mon1Bounds.y + 100;
    const int rightTargetX = mon2Bounds.x + 150;
    const int rightTargetY = mon2Bounds.y + 120;
    bool placedBoth = false;
    for (int retry = 0; retry < 40 && !placedBoth; ++retry) {
        CHECK(comp.placeWindow(leftWin, leftTargetX, leftTargetY, 200, 150));
        CHECK(comp.placeWindow(rightWin, rightTargetX, rightTargetY, 200, 150));
        comp.pollEvents();
        const auto ls = comp.queryWindow(leftWin);
        const auto rs = comp.queryWindow(rightWin);
        if (ls && rs && ls->frame.x == leftTargetX && rs->frame.x == rightTargetX) {
            placedBoth = true;
            break;
        }
        ::usleep(10000);
    }
    CHECK(placedBoth);

    layers.clear();
    leased = comp.acquireClientLayers(layers);
    CHECK(leased.size() == 2);
    CHECK(layers.size() == 2);

    bool sawMon1 = false;
    bool sawMon2 = false;
    for (size_t i = 0; i < layers.size() && i < leased.size(); ++i) {
        const auto* shm = std::get_if<render::ShmClientLayer>(&layers[i].content);
        CHECK(shm != nullptr && shm->image != nullptr);
        if (shm && shm->image) {
            SkPixmap pm;
            if (shm->image->peekPixels(&pm) && pm.width() > 0 && pm.height() > 0) {
                const uint32_t px = *pm.addr32(0, 0);
                // BGRA premul for ARGB 0xFF112233 is 0xFF112233 in little-endian uint32.
                if (px == 0xFF112233u) {
                    CHECK(leased[i].monitorId == mon1);
                    sawMon1 = true;
                } else if (px == 0xFF445566u) {
                    CHECK(leased[i].monitorId == mon2);
                    sawMon2 = true;
                }
            }
        }
    }
    CHECK(sawMon1 && sawMon2);

    compositor::WaylandCompositor::FramePresentation pres;
    pres.timestampNs = 1000000000LL;
    pres.sequence = 1;
    pres.refreshNs = 16666667u;
    comp.releaseClientLayers(leased, &pres);
    leased.clear();
    layers.clear();

    leftClient.terminate();
    rightClient.terminate();
    for (int retry = 0; retry < 50 && !comp.windows().empty(); ++retry) {
        comp.pollEvents();
        ::usleep(20000);
    }
    (void)comp.takeRetiredImages();
    CHECK(comp.windows().empty());
    std::cout << "  Case 1 passed (mon1=" << mon1 << ", mon2=" << mon2 << ")" << std::endl;

    // -------------------------------------------------------------------------
    // 2. Truncated unsealed SHM memfd safety (must not SIGBUS)
    // -------------------------------------------------------------------------
    std::cout << "[case 2] Truncated unsealed wl_shm memfd safety..." << std::endl;
    ChildProcess truncClient =
        spawnClient(clientBin, {"--app-id", "trunc-win", "--size", "128x128", "--color", "FF778899"}, sock);
    CHECK(truncClient.pid > 0);
    CHECK(truncClient.waitLine("ready", 4000));
    const uint64_t truncWin = waitNewWindow(comp, {});
    CHECK(truncWin != 0);

    // Wait until the client has committed at least one SHM frame, then freeze it
    // and drain any queued Wayland commits so no fresh buffer can arrive after truncation.
    bool readyForTrunc = false;
    for (int retry = 0; retry < 60 && !readyForTrunc; ++retry) {
        comp.pollEvents();
        for (const auto& node : comp.backend()->window_surfaces(truncWin)) {
            auto surf = comp.backend()->surface(node.surface);
            if (!surf) continue;
            if (auto fr = surf->acquire()) {
                auto img = surf->image(fr->image_id);
                if (img && img->type == brocompositor::ImageHandleType::ShmFd && !img->planes.empty()) {
                    readyForTrunc = true;
                }
                surf->release(*fr);
            }
        }
        if (!readyForTrunc) ::usleep(20000);
    }
    CHECK(readyForTrunc);

    ::kill(truncClient.pid, SIGSTOP);
    for (int drain = 0; drain < 5; ++drain) {
        comp.pollEvents();
        ::usleep(5000);
    }

    bool truncated = false;
    for (const auto& node : comp.backend()->window_surfaces(truncWin)) {
        auto surf = comp.backend()->surface(node.surface);
        if (!surf) continue;
        auto fr = surf->acquire();
        if (!fr) continue;
        auto img = surf->image(fr->image_id);
        if (img && img->type == brocompositor::ImageHandleType::ShmFd && !img->planes.empty()) {
            const int fd = brocompositor::wl::fd_of(img->planes[0].handle);
            if (fd >= 0) {
                // Shrink the unsealed memfd far below 128*128*4 before acquireClientLayers reads it.
                const int rc = ::ftruncate(fd, 16);
                CHECK(rc == 0);
                truncated = (rc == 0);
            }
        }
        surf->release(*fr);
    }
    CHECK(truncated);

    // Must not crash with SIGBUS, and must reject the truncated surface cleanly.
    layers.clear();
    leased = comp.acquireClientLayers(layers);
    CHECK(layers.empty());
    CHECK(leased.empty());
    comp.releaseClientLayers(leased);

    ::kill(truncClient.pid, SIGCONT);
    truncClient.terminate();
    for (int retry = 0; retry < 50 && !comp.windows().empty(); ++retry) {
        comp.pollEvents();
        ::usleep(20000);
    }
    (void)comp.takeRetiredImages();
    std::cout << "  Case 2 passed (truncated SHM safely rejected without SIGBUS)" << std::endl;

    // -------------------------------------------------------------------------
    // 3. Abrupt client disconnect (SIGKILL) while frames are leased
    // -------------------------------------------------------------------------
    std::cout << "[case 3] Abrupt client disconnect mid-lease & retired-image cleanup..." << std::endl;
    ChildProcess killClient =
        spawnClient(clientBin, {"--app-id", "kill-win", "--size", "160x120", "--color", "FFAABBCC", "--dmabuf"}, sock);
    CHECK(killClient.pid > 0);
    CHECK(killClient.waitLine("ready", 4000));
    const uint64_t killWin = waitNewWindow(comp, {});
    CHECK(killWin != 0);

    for (int retry = 0; retry < 60; ++retry) {
        comp.pollEvents();
        layers.clear();
        leased = comp.acquireClientLayers(layers);
        if (!leased.empty()) break;
        ::usleep(20000);
    }
    CHECK(!leased.empty());
    const uint64_t leasedImageId = leased.empty() ? 0 : leased[0].frame.image_id;
    CHECK(leasedImageId != 0);

    // Kill the client violently while we still hold the leased frames.
    killClient.terminate(SIGKILL);
    for (int retry = 0; retry < 60 && !comp.windows().empty(); ++retry) {
        comp.pollEvents();
        ::usleep(20000);
    }
    CHECK(comp.windows().empty());

    // Now deliver presentation feedback and return the leased frames for the dead client.
    pres.sequence = 2;
    pres.timestampNs += 16666667LL;
    comp.releaseClientLayers(leased, &pres);
    leased.clear();
    layers.clear();

    // Poll until the server finishes tearing down the killed client's wl_surface
    // and reports leasedImageId as retired.
    bool sawRetired = false;
    for (int retry = 0; retry < 50 && !sawRetired; ++retry) {
        comp.pollEvents();
        const auto retired = comp.takeRetiredImages();
        if (std::find(retired.begin(), retired.end(), leasedImageId) != retired.end()) {
            sawRetired = true;
            break;
        }
        ::usleep(10000);
    }
    CHECK(sawRetired);
    // Retired images must be reported once.
    CHECK(comp.takeRetiredImages().empty());
    std::cout << "  Case 3 passed (retired image " << leasedImageId << " cleanly after mid-lease SIGKILL)" << std::endl;

    comp.shutdown();
    CHECK(!comp.isRunning());

    if (gFailures > 0) {
        std::cerr << "FAIL: " << gFailures << " check(s) failed" << std::endl;
        return 1;
    }
    std::cout << "=== bro_compositor_edges_test: ALL TESTS PASSED (100%) ===" << std::endl;
    return 0;
#endif
}
