#include "util/main_loop_wake.h"

#include <mutex>

namespace bro::util {

namespace {
std::mutex g_wakerMu;
void (*g_waker)(void*) = nullptr;
void* g_wakerCtx = nullptr;
}

void wakeMainLoop() {
    std::lock_guard<std::mutex> lk(g_wakerMu);
    if (g_waker) g_waker(g_wakerCtx);
}

void setMainLoopWaker(void (*waker)(void*), void* ctx) {
    std::lock_guard<std::mutex> lk(g_wakerMu);
    g_waker = waker;
    g_wakerCtx = waker ? ctx : nullptr;
}

}  // namespace bro::util
