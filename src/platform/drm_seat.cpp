#include "platform/drm_seat.h"

#include <chrono>
#include <thread>
#ifdef __linux__
#include <unistd.h>
#endif

namespace bro::platform {

DrmSeatPlatform::DrmSeatPlatform() = default;

DrmSeatPlatform::~DrmSeatPlatform() {
#ifdef __linux__
    activeLock_.reset();
    openDevicesByFd_.clear();
    seat_.reset();
    sessionMgr_.reset();
    inhibitorMgr_.reset();
#endif
}

bool DrmSeatPlatform::initSeat(const std::string& seatName) {
#ifdef __linux__
    broseat::SeatConfig cfg;
    cfg.seat_name = seatName;
    std::string err;
    seat_ = broseat::Seat::create(cfg, &err);
    if (seat_) {
        for (int i = 0; i < 20 && !seat_->is_active(); ++i) {
            seat_->dispatch(50);
            if (seat_->is_active()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        seatActive_ = seat_->is_active();
    } else {
        seatActive_ = false;
    }

    sessionMgr_ = broseat::SessionManager::create(&err);
    sessionActive_ = (sessionMgr_ != nullptr);

    inhibitorMgr_ = broseat::InhibitManager::create(&err);

    return seat_ != nullptr;
#else
    (void)seatName;
    return false;
#endif
}

int DrmSeatPlatform::openDevice(const std::string& path) {
#ifdef __linux__
    if (!seat_) return -1;
    std::string err;
    auto dev = seat_->open_device(path, &err);
    if (!dev || !dev->is_valid()) return -1;
    int fd = dev->fd();
    openDevicesByFd_[fd] = std::move(dev);
    return fd;
#else
    (void)path;
    return -1;
#endif
}

void DrmSeatPlatform::closeDevice(int fd) {
#ifdef __linux__
    auto it = openDevicesByFd_.find(fd);
    if (it != openDevicesByFd_.end()) {
        it->second->close();
        openDevicesByFd_.erase(it);
    } else if (fd >= 0) {
        // Fallback fd opened directly via ::open() when seat->openDevice() failed.
        ::close(fd);
    }
#else
    (void)fd;
#endif
}

bool DrmSeatPlatform::switchVT(int vtNumber) {
#ifdef __linux__
    if (!seat_) return false;
    return seat_->switch_vt(vtNumber) == 0;
#else
    (void)vtNumber;
    return false;
#endif
}

bool DrmSeatPlatform::startGraphicalSession() {
#ifdef __linux__
    return broseat::start_unit(std::string(broseat::kGraphicalSessionTarget));
#else
    return false;
#endif
}

bool DrmSeatPlatform::stopGraphicalSession() {
#ifdef __linux__
    return broseat::stop_unit(std::string(broseat::kGraphicalSessionTarget));
#else
    return false;
#endif
}

bool DrmSeatPlatform::isGraphicalSessionActive() const {
#ifdef __linux__
    return broseat::is_unit_active(std::string(broseat::kGraphicalSessionTarget));
#else
    return false;
#endif
}

bool DrmSeatPlatform::importEnvironment(const std::vector<std::string>& envVars) {
#ifdef __linux__
    return broseat::export_environment(envVars);
#else
    (void)envVars;
    return false;
#endif
}

bool DrmSeatPlatform::hasSessionManager() const {
#ifdef __linux__
    return sessionMgr_ != nullptr;
#else
    return false;
#endif
}

bool DrmSeatPlatform::hasInhibitManager() const {
#ifdef __linux__
    return inhibitorMgr_ != nullptr;
#else
    return false;
#endif
}

bool DrmSeatPlatform::setIdleInhibited(bool inhibit, const std::string& reason) {
#ifdef __linux__
    if (!inhibitorMgr_) return false;
    if (inhibit) {
        activeLock_ = inhibitorMgr_->inhibit("idle:sleep", "bro", reason);
        idleInhibited_ = (activeLock_ != nullptr && activeLock_->is_held());
        return idleInhibited_;
    } else {
        activeLock_.reset();
        idleInhibited_ = false;
        return true;
    }
#else
    (void)inhibit;
    (void)reason;
    return false;
#endif
}

bool DrmSeatPlatform::isIdleInhibited() const {
    return idleInhibited_;
}

bool DrmSeatPlatform::isSeatActive() const {
#ifdef __linux__
    return seat_ && seat_->is_active();
#else
    return false;
#endif
}

void DrmSeatPlatform::pollEvents() {
#ifdef __linux__
    if (seat_) {
        seat_->dispatch(0);
        bool currentActive = seat_->is_active();
        if (currentActive != seatActive_) {
            seatActive_ = currentActive;
            if (activeCallback_) activeCallback_(seatActive_);
        }
    }
#endif
}

} // namespace bro::platform
