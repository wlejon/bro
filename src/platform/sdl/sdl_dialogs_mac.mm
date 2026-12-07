// Cancelling a native dialog that is up (Dialogs::cancelBlocking, `bro-ctl
// pick --cancel`). SDL shows a file panel as a sheet on the window and a
// message box as a sheet run modally, or as an app-modal panel when there is
// no window; this closes whichever is up as the Cancel button would. Called
// on any thread: the work is queued on the main queue, which AppKit serves in
// the modal run loop modes too, so it runs while the main thread waits in the
// dialog.
#import <AppKit/AppKit.h>

#include <SDL3/SDL.h>

#include "util/log.h"

namespace bro::platform {

void sdlMacCancelDialog(SDL_Window* window) {
    dispatch_async(dispatch_get_main_queue(), ^{
        NSWindow* nswindow = window ? (__bridge NSWindow*)SDL_GetPointerProperty(
                                          SDL_GetWindowProperties(window),
                                          SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr)
                                    : nil;
        if (NSWindow* sheet = nswindow.attachedSheet) {
            [nswindow endSheet:sheet returnCode:NSModalResponseCancel];
            LOG_INFO("dialog: closed the window's sheet");
        } else if (NSApp.modalWindow) {
            [NSApp abortModal];
            LOG_INFO("dialog: aborted the modal panel");
        }
    });
}

} // namespace bro::platform
