#include "net/rtc/transport/address_watch.h"

#include <algorithm>
#include <limits>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#endif

namespace bro::net::rtc {

namespace {

constexpr Micros kNever = std::numeric_limits<Micros>::max();
constexpr Micros kSettles = 200'000;    // the changes of one move come close together
constexpr Micros kLooks = 2'000'000;    // where nothing tells of them

#ifdef _WIN32
void NETIOAPI_API_ onChange(void* watch, MIB_UNICASTIPADDRESS_ROW*, MIB_NOTIFICATION_TYPE) {
    static_cast<AddressWatch*>(watch)->changed();
}
#endif

}  // namespace

AddressWatch::AddressWatch(NetWaiter& waiter) : waiter_(waiter) {
#ifdef _WIN32
    HANDLE handle = nullptr;
    if (NotifyUnicastIpAddressChange(AF_UNSPEC, &onChange, this, FALSE, &handle) == NO_ERROR) notice_ = handle;
#endif
    if (notice_) at_ = kNever;
}

AddressWatch::~AddressWatch() {
#ifdef _WIN32
    // Waits for a notice that is being given.
    if (notice_) CancelMibChangeNotify2(notice_);
#endif
}

void AddressWatch::changed() {
    changed_ = true;
    waiter_.wake();
}

bool AddressWatch::due(Micros now) {
    if (changed_.exchange(false)) at_ = std::min(at_, now + kSettles);
    if (now < at_) return false;
    at_ = notice_ ? kNever : now + kLooks;
    return true;
}

}  // namespace bro::net::rtc
