#pragma once

#include "embed/embed.h"

namespace bro::engine {
struct WindowHost;
}

namespace bro::platform {
class Window;
}

namespace bro::bronze_host {

bool windowIsHeadless();
engine::WindowHost* windowChildHost();
platform::Window* windowCurrentPlatform();
void windowSetSizeImpl(int32_t width, int32_t height);
void windowGetSizeImpl(int& wOut, int& hOut);

void installWindowDesktopApi(bronze::embed::Value winObj,
                             bronze::embed::Value nativeWinObj);

}  // namespace bro::bronze_host
