# The platform layer: backend-neutral interfaces (window.h, event_loop.h,
# keys.h, ...) and the backends behind them. See README.md.

add_library(bro_platform STATIC
    # interfaces and policy
    window_system.cpp keys.cpp dialogs.cpp evdev_keymap.cpp clipboard_image.cpp
    clipboard_html.cpp
    # headless: windows in this process alone
    offscreen/offscreen_window_system.cpp preferred_locales.cpp
    # desktop integration
    desktop_platform.cpp desktop_bell.cpp desktop_progress.cpp desktop_badge.cpp
    login_item.cpp
    desktop_notifications.cpp desktop_tray.cpp desktop_hotkeys.cpp
    desktop_single_instance.cpp control_socket.cpp permission_prompts.cpp
    reveal_path.cpp broadcast_stream.cpp desktop_now_playing.cpp speech.cpp spelling.cpp)
target_include_directories(bro_platform PUBLIC ${bro_SOURCE_DIR}/src)
if(WIN32)
    # The Win32 window system.
    target_sources(bro_platform PRIVATE
        win32/win32_window_system.cpp win32/win32_window.cpp win32/win32_messages.cpp
        win32/win32_ime.cpp win32/win32_keys.cpp win32/win32_event_loop.cpp
        win32/win32_displays.cpp win32/win32_clipboard.cpp win32/win32_dialogs.cpp
        win32/win32_drag.cpp win32/win32_drop.cpp win32/win32_click_through.cpp
        win32/win32_gamepads.cpp win32/win32_printing.cpp)
    target_link_libraries(bro_platform PRIVATE imm32 winmm wtsapi32 comdlg32 gdi32)
    # Toasts under the app's AppUserModelID (WinRT, runtimeobject).
    target_sources(bro_platform PRIVATE desktop_notifications_win.cpp desktop_tray_win.cpp)
    # The media controls (SystemMediaTransportControls).
    target_sources(bro_platform PRIVATE desktop_now_playing_win.cpp)
    # The session's screen and input for a bro that is the OS shell (desktop_session.h).
    target_sources(bro_platform PRIVATE desktop_session_win.cpp)
    # The desktop's pixels (screen_grab.h): DXGI duplication, GDI fallback; one
    # window's own picture (PrintWindow) and its frame (dwmapi).
    target_sources(bro_platform PRIVATE screen_grab_win.cpp)
    target_link_libraries(bro_platform PRIVATE d3d11 shcore dwmapi)
    # Scheduled launches (app_schedule.h): Task Scheduler.
    target_sources(bro_platform PRIVATE app_schedule_win.cpp)
    target_link_libraries(bro_platform PRIVATE taskschd oleaut32)
    # Its keyboard: hotkeys through a low-level hook (desktop_hotkeys.h).
    target_sources(bro_platform PRIVATE desktop_shell_keyboard_win.cpp)
    target_link_libraries(bro_platform PRIVATE shell32 ole32 uuid runtimeobject)
    # The system's voices (speech.h): SAPI.
    target_sources(bro_platform PRIVATE speech_win.cpp)
    # The system's spell checker (spelling.h).
    target_sources(bro_platform PRIVATE spelling_win.cpp)
    # Serial, HID, MIDI and Bluetooth devices (devices/backend.h).
    target_sources(bro_platform PRIVATE
        devices/win_device.cpp devices/win_serial.cpp devices/win_hid.cpp
        devices/win_midi.cpp devices/win_bluetooth.cpp)
    target_link_libraries(bro_platform PRIVATE setupapi cfgmgr32 hid windowsapp)
    # One program holds one version of C++/WinRT: the headers libremidi
    # generates in the build folder, where it is in the build.
    set_source_files_properties(devices/win_bluetooth.cpp PROPERTIES
        INCLUDE_DIRECTORIES "${CMAKE_BINARY_DIR}/cppwinrt")
    # The adapter driving a window's monitor (Win32Window::displayAdapterLuid).
    target_link_libraries(bro_platform PRIVATE dxgi)
elseif(APPLE)
    # The Cocoa window system.
    set(_bro_cocoa
        cocoa/cocoa_window_system.mm cocoa/cocoa_window.mm cocoa/cocoa_view.mm
        cocoa/cocoa_event_loop.mm cocoa/cocoa_keys.mm cocoa/cocoa_cursor.mm
        cocoa/cocoa_displays.mm cocoa/cocoa_clipboard.mm cocoa/cocoa_dialogs.mm
        cocoa/cocoa_drag.mm cocoa/cocoa_gamepads.mm)
    target_sources(bro_platform PRIVATE ${_bro_cocoa})
    set_source_files_properties(${_bro_cocoa} PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(bro_platform PRIVATE "-framework Carbon" "-framework CoreHaptics"
        "-framework GameController" "-framework IOKit" "-framework QuartzCore"
        "-framework UniformTypeIdentifiers")
    # UNUserNotificationCenter (notifications from a bundled bro).
    target_sources(bro_platform PRIVATE desktop_notifications_mac.mm desktop_tray_mac.mm
                                                desktop_hotkeys_mac.mm desktop_progress_mac.mm
                                                desktop_now_playing_mac.mm desktop_badge_mac.mm)
    set_source_files_properties(desktop_notifications_mac.mm desktop_tray_mac.mm desktop_hotkeys_mac.mm
                                desktop_progress_mac.mm desktop_now_playing_mac.mm desktop_badge_mac.mm
                                PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(bro_platform PRIVATE "-framework AppKit" "-framework UserNotifications"
        "-framework MediaPlayer")
    # The desktop's pixels (screen_grab.h): ScreenCaptureKit.
    target_sources(bro_platform PRIVATE screen_grab_mac.mm)
    set_source_files_properties(screen_grab_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(bro_platform PRIVATE "-framework ScreenCaptureKit" "-framework CoreGraphics")
    # The system's voices (speech.h): AVSpeechSynthesizer; its spell checker
    # (spelling.h): NSSpellChecker.
    target_sources(bro_platform PRIVATE speech_mac.mm spelling_mac.mm)
    set_source_files_properties(speech_mac.mm spelling_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(bro_platform PRIVATE "-framework AVFoundation" "-framework Foundation")
    # Scheduled launches (app_schedule.h): launchd user agents.
    target_sources(bro_platform PRIVATE app_schedule_launchd.cpp)
    # Serial, HID, MIDI and Bluetooth devices (devices/backend.h).
    target_sources(bro_platform PRIVATE
        devices/unix_serial.cpp devices/mac_devices.cpp devices/mac_midi.cpp devices/mac_bluetooth.mm)
    set_source_files_properties(devices/mac_bluetooth.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(bro_platform PRIVATE "-framework CoreMIDI" "-framework CoreBluetooth")
endif()
# The devices' other half, and those a program makes (devices/devices.h).
target_sources(bro_platform PRIVATE
    devices/hub.cpp devices/loopback.cpp devices/hid_descriptor.cpp)
# The agent control channel's transport (control_socket.cpp, control_protocol.h)
# and the shell's permission prompts (permission_prompts.cpp).
target_link_libraries(bro_platform PUBLIC brolink)

find_package(Vulkan REQUIRED)
target_link_libraries(bro_platform PUBLIC bro_util Vulkan::Headers)
# vkGetInstanceProcAddr, for the window surfaces.
target_link_libraries(bro_platform PRIVATE Vulkan::Vulkan)
target_link_libraries(bro_platform PRIVATE broimage::broimage ${CMAKE_DL_LIBS})

# DRM input reads libinput through udev; without both it reports itself
# unavailable (DrmInputPlatform::init returns false).
set(_bro_have_libinput 0)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # The DRM window system (the KMS/libinput halves are drm_seat / drm_input).
    target_sources(bro_platform PRIVATE drm_window_system.cpp drm_seat.cpp drm_input.cpp)
    target_link_libraries(bro_platform PUBLIC broseat)
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(LIBINPUT QUIET IMPORTED_TARGET libinput)
        pkg_check_modules(LIBUDEV QUIET IMPORTED_TARGET libudev)
        if(TARGET PkgConfig::LIBINPUT AND TARGET PkgConfig::LIBUDEV)
            target_link_libraries(bro_platform PRIVATE PkgConfig::LIBINPUT PkgConfig::LIBUDEV)
            set(_bro_have_libinput 1)
        else()
            message(STATUS "bro: libinput or libudev not found; DRM input is unavailable")
        endif()
    endif()
    set(_bro_have_pipewire 0)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(PIPEWIRE QUIET IMPORTED_TARGET libpipewire-0.3)
        if(TARGET PkgConfig::PIPEWIRE)
            target_link_libraries(bro_platform PRIVATE PkgConfig::PIPEWIRE)
            set(_bro_have_pipewire 1)
        endif()
    endif()
    target_compile_definitions(bro_platform PRIVATE BRO_HAVE_PIPEWIRE=${_bro_have_pipewire})
endif()
target_compile_definitions(bro_platform PUBLIC BRO_HAVE_LIBINPUT=${_bro_have_libinput})

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # The Wayland window system (through browl), the services it shares with
    # the DRM one, and the desktop's pixels.
    target_sources(bro_platform PRIVATE
        wayland/wayland_window_system.cpp wayland/wayland_window.cpp
        wayland/wayland_event_loop.cpp wayland/wayland_keys.cpp
        wayland/window_frame.cpp wayland/title_bar.cpp
        linux/linux_system_info.cpp linux/linux_gamepads.cpp linux/linux_dialogs.cpp
        linux/portal_theme.cpp
        screen_grab_wayland.cpp speech_linux.cpp)
    target_link_libraries(bro_platform PRIVATE browl)
    # File dialogs, the theme, scheduled launches (app_schedule.h) and desktop
    # notifications over D-Bus.
    set(_bro_have_brodbus 0)
    if(TARGET brodbus::brodbus)
        target_sources(bro_platform PRIVATE app_schedule_systemd.cpp desktop_tray_linux.cpp)
        target_link_libraries(bro_platform PRIVATE brodbus::brodbus)
        set(_bro_have_brodbus 1)
        # The media controls (MPRIS).
        target_sources(bro_platform PRIVATE desktop_now_playing_linux.cpp)
    else()
        target_sources(bro_platform PRIVATE app_schedule_none.cpp)
    endif()
    target_compile_definitions(bro_platform PRIVATE BRO_HAVE_BRODBUS=${_bro_have_brodbus})
    # Serial, HID, MIDI (ALSA) and Bluetooth (BlueZ, over D-Bus) devices
    # (devices/backend.h).
    target_sources(bro_platform PRIVATE
        devices/unix_serial.cpp devices/linux_speed.cpp devices/linux_devices.cpp
        devices/linux_midi.cpp devices/linux_bluetooth.cpp)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(ALSA QUIET IMPORTED_TARGET alsa)
        if(TARGET PkgConfig::ALSA)
            target_link_libraries(bro_platform PRIVATE PkgConfig::ALSA)
            target_compile_definitions(bro_platform PRIVATE BRO_HAVE_ALSA=1)
        else()
            message(STATUS "bro: alsa not found; MIDI devices are unavailable")
        endif()
    endif()
endif()

if(BRO_BUILD_TESTS)
    # Where a window opening at a kept place goes (window_fit.h; pure).
    add_executable(bro_window_fit_test tests/test_window_fit.cpp)
    target_include_directories(bro_window_fit_test PRIVATE ${bro_SOURCE_DIR}/src)
    target_compile_features(bro_window_fit_test PRIVATE cxx_std_20)
    # Markup as each system's clipboard holds it (clipboard_html.h; pure).
    add_executable(bro_clipboard_html_test tests/test_clipboard_html.cpp clipboard_html.cpp)
    target_include_directories(bro_clipboard_html_test PRIVATE ${bro_SOURCE_DIR}/src)
    target_compile_features(bro_clipboard_html_test PRIVATE cxx_std_20)
endif()

if(BRO_BUILD_TESTS AND APPLE)
    # AppKit events through the Cocoa window system, on a window never shown.
    add_executable(bro_cocoa_window_test tests/test_cocoa_window.mm)
    set_source_files_properties(tests/test_cocoa_window.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(bro_cocoa_window_test PRIVATE bro_platform "-framework AppKit" "-framework Carbon")
    # The menu bar's icon, global hotkeys and the Dock's progress bar, for real.
    add_executable(bro_desktop_mac_test tests/test_desktop_mac.mm)
    set_source_files_properties(tests/test_desktop_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(bro_desktop_mac_test PRIVATE bro_platform "-framework AppKit" "-framework Carbon")
endif()

if(BRO_BUILD_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # The desktop services (linux/), against a fake portal and message box.
    add_executable(bro_linux_services_test tests/test_linux_services.cpp)
    target_link_libraries(bro_linux_services_test PRIVATE bro_platform bro_util)
    if(TARGET brodbus::brodbus)
        target_link_libraries(bro_linux_services_test PRIVATE brodbus::brodbus)
        target_compile_definitions(bro_linux_services_test PRIVATE BRO_HAVE_BRODBUS=1)
    endif()

    # The title bar bro draws itself (wayland/title_bar.h; pure).
    add_executable(bro_title_bar_test tests/test_title_bar.cpp wayland/title_bar.cpp)
    target_include_directories(bro_title_bar_test PRIVATE ${bro_SOURCE_DIR}/src)
    target_link_libraries(bro_title_bar_test PRIVATE browl)
    target_compile_features(bro_title_bar_test PRIVATE cxx_std_20)

    add_executable(bro_drm_screen_test tests/test_drm_screen.cpp)
    target_link_libraries(bro_drm_screen_test PRIVATE
        bro_platform
        bro_render
        bro_util
        broseat
        brodmabuf::brodmabuf
        Vulkan::Vulkan
    )
    target_include_directories(bro_drm_screen_test PRIVATE ${bro_SOURCE_DIR}/src)
endif()
