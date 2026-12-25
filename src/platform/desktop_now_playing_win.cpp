// What Windows shows of the media session: the media flyout, the lock screen
// and the media keys (desktop_now_playing.h), through the
// SystemMediaTransportControls of the app's main window. An unpackaged process
// has them by its HWND only, so there are none before the window is there.
//
// Buttons and seeks arrive on threads of Windows' own and are queued.

#include "platform/desktop_now_playing.h"

#include "platform/desktop_platform.h"
#include "platform/win32/win32_window.h"
#include "util/log.h"

#include <windows.h>
#include <roapi.h>
#include <shcore.h>
#include <windows.foundation.h>
#include <windows.media.h>
#include <windows.storage.streams.h>
#include <SystemMediaTransportControlsInterop.h>
#include <wrl/client.h>
#include <wrl/event.h>
#include <wrl/ftm.h>
#include <wrl/implements.h>
#include <wrl/wrappers/corewrappers.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>

namespace bro::platform::desktop {

namespace {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Wrappers::HStringReference;
namespace media = ABI::Windows::Media;
namespace streams = ABI::Windows::Storage::Streams;
using ABI::Windows::Foundation::ITypedEventHandler;
using ABI::Windows::Foundation::TimeSpan;

// Agile, so that they run where Windows calls them and never wait for the main
// thread.
template <class Handler>
using Agile = Microsoft::WRL::Implements<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, Handler,
                                         Microsoft::WRL::FtmBase>;
using ButtonHandler = Agile<ITypedEventHandler<media::SystemMediaTransportControls*,
                                               media::SystemMediaTransportControlsButtonPressedEventArgs*>>;
using PositionHandler = Agile<ITypedEventHandler<media::SystemMediaTransportControls*,
                                                 media::PlaybackPositionChangeRequestedEventArgs*>>;

TimeSpan spanOf(double seconds) {
    TimeSpan t;
    t.Duration = static_cast<INT64>(std::llround(std::clamp(seconds, 0.0, 1e9) * 1e7));
    return t;
}

HRESULT pressed(media::ISystemMediaTransportControlsButtonPressedEventArgs* args) {
    media::SystemMediaTransportControlsButton button{};
    if (!args || FAILED(args->get_Button(&button))) return S_OK;
    const auto action = [&]() -> std::optional<MediaAction> {
        switch (button) {
            case media::SystemMediaTransportControlsButton_Play: return MediaAction::Play;
            case media::SystemMediaTransportControlsButton_Pause: return MediaAction::Pause;
            case media::SystemMediaTransportControlsButton_Stop: return MediaAction::Stop;
            case media::SystemMediaTransportControlsButton_Next: return MediaAction::Next;
            case media::SystemMediaTransportControlsButton_Previous: return MediaAction::Previous;
            case media::SystemMediaTransportControlsButton_FastForward: return MediaAction::SeekForward;
            case media::SystemMediaTransportControlsButton_Rewind: return MediaAction::SeekBackward;
            default: return std::nullopt;
        }
    }();
    if (action) queueMediaCommand({*action, 0});
    return S_OK;
}

HRESULT moved(media::IPlaybackPositionChangeRequestedEventArgs* args) {
    TimeSpan to{};
    if (args && SUCCEEDED(args->get_RequestedPlaybackPosition(&to)))
        queueMediaCommand({MediaAction::SeekTo, static_cast<double>(to.Duration) * 1e-7});
    return S_OK;
}

class Controls {
public:
    void show(const NowPlaying& now) {
        if (!now.active) return hide();
        if (!open()) return;
        const auto can = [&](MediaAction a) -> boolean { return (now.actions & mediaActionBit(a)) != 0; };
        const boolean toggles = can(MediaAction::PlayPause);
        controls_->put_IsEnabled(true);
        controls_->put_IsPlayEnabled(toggles || can(MediaAction::Play));
        controls_->put_IsPauseEnabled(toggles || can(MediaAction::Pause));
        controls_->put_IsStopEnabled(can(MediaAction::Stop));
        controls_->put_IsNextEnabled(can(MediaAction::Next));
        controls_->put_IsPreviousEnabled(can(MediaAction::Previous));
        controls_->put_IsFastForwardEnabled(can(MediaAction::SeekForward));
        controls_->put_IsRewindEnabled(can(MediaAction::SeekBackward));
        controls_->put_PlaybackStatus(now.playing ? media::MediaPlaybackStatus_Playing : media::MediaPlaybackStatus_Paused);
        describe(now);
        timeline(now, can(MediaAction::SeekTo));
    }

private:
    bool open() {
        const auto& windows = win32::allWindows();
        const HWND window = windows.empty() ? nullptr : windows.front()->hwnd();
        if (!window) return false;
        if (controls_ && window == window_) return true;
        hide();
        controls_.Reset();
        more_.Reset();
        described_ = false;

        const HStringReference name(RuntimeClass_Windows_Media_SystemMediaTransportControls);
        ComPtr<ISystemMediaTransportControlsInterop> interop;
        HRESULT hr = RoGetActivationFactory(name.Get(), IID_PPV_ARGS(&interop));
        if (SUCCEEDED(hr)) hr = interop->GetForWindow(window, IID_PPV_ARGS(&controls_));
        if (SUCCEEDED(hr)) hr = controls_.As(&more_);
        if (FAILED(hr)) {
            if (!warned_) LOG_WARN("media session: no transport controls for the window (0x%08lx)", static_cast<unsigned long>(hr));
            warned_ = true;
            controls_.Reset();
            return false;
        }
        window_ = window;
        // (They end with the window's controls: nothing here is captured.)
        EventRegistrationToken token{};
        controls_->add_ButtonPressed(
            Callback<ButtonHandler>([](media::ISystemMediaTransportControls*,
                                       media::ISystemMediaTransportControlsButtonPressedEventArgs* args) {
                return pressed(args);
            }).Get(),
            &token);
        more_->add_PlaybackPositionChangeRequested(
            Callback<PositionHandler>([](media::ISystemMediaTransportControls*,
                                         media::IPlaybackPositionChangeRequestedEventArgs* args) {
                return moved(args);
            }).Get(),
            &token);
        return true;
    }

    void hide() {
        if (!controls_) return;
        ComPtr<media::ISystemMediaTransportControlsDisplayUpdater> display;
        if (SUCCEEDED(controls_->get_DisplayUpdater(&display))) {
            display->ClearAll();
            display->Update();
        }
        controls_->put_PlaybackStatus(media::MediaPlaybackStatus_Closed);
        controls_->put_IsEnabled(false);
        described_ = false;
    }

    void describe(const NowPlaying& now) {
        if (described_ && now.title == title_ && now.artist == artist_ && now.album == album_ && now.artwork == artwork_)
            return;
        ComPtr<media::ISystemMediaTransportControlsDisplayUpdater> display;
        ComPtr<media::IMusicDisplayProperties> music;
        if (FAILED(controls_->get_DisplayUpdater(&display))) return;
        display->ClearAll();
        display->put_Type(media::MediaPlaybackType_Music);
        if (SUCCEEDED(display->get_MusicProperties(&music))) {
            const std::wstring title = utf8ToWide(now.title), artist = utf8ToWide(now.artist), album = utf8ToWide(now.album);
            music->put_Title(HStringReference(title.c_str(), static_cast<unsigned>(title.size())).Get());
            music->put_Artist(HStringReference(artist.c_str(), static_cast<unsigned>(artist.size())).Get());
            ComPtr<media::IMusicDisplayProperties2> more;
            if (SUCCEEDED(music.As(&more)))
                more->put_AlbumTitle(HStringReference(album.c_str(), static_cast<unsigned>(album.size())).Get());
        }
        if (const auto picture = pictureOf(now.artwork)) display->put_Thumbnail(picture.Get());
        display->Update();
        title_ = now.title;
        artist_ = now.artist;
        album_ = now.album;
        artwork_ = now.artwork;
        described_ = true;
    }

    static ComPtr<streams::IRandomAccessStreamReference> pictureOf(const std::string& path) {
        ComPtr<streams::IRandomAccessStreamReference> picture;
        if (path.empty()) return picture;
        ComPtr<streams::IRandomAccessStream> file;
        ComPtr<streams::IRandomAccessStreamReferenceStatics> make;
        constexpr DWORD kRead = 0;      // Windows.Storage.FileAccessMode.Read
        const HStringReference name(RuntimeClass_Windows_Storage_Streams_RandomAccessStreamReference);
        if (FAILED(CreateRandomAccessStreamOnFile(utf8ToWide(path).c_str(), kRead, IID_PPV_ARGS(&file))) ||
            FAILED(RoGetActivationFactory(name.Get(), IID_PPV_ARGS(&make))) ||
            FAILED(make->CreateFromStream(file.Get(), &picture))) {
            LOG_WARN("media session: the artwork '%s' cannot be shown", path.c_str());
            picture.Reset();
        }
        return picture;
    }

    // Windows runs the position on from here by itself. Without a length there
    // is no bar to show; one with equal ends says that it cannot be moved.
    void timeline(const NowPlaying& now, bool movable) {
        ComPtr<IInspectable> made;
        ComPtr<media::ISystemMediaTransportControlsTimelineProperties> line;
        const HStringReference name(RuntimeClass_Windows_Media_SystemMediaTransportControlsTimelineProperties);
        if (FAILED(RoActivateInstance(name.Get(), &made)) || FAILED(made.As(&line))) return;
        const double length = std::isfinite(now.duration) ? std::max(0.0, now.duration) : 0.0;
        const double at = std::isfinite(now.position) ? std::clamp(now.position, 0.0, length) : 0.0;
        line->put_StartTime(spanOf(0));
        line->put_EndTime(spanOf(length));
        line->put_MinSeekTime(spanOf(movable ? 0 : at));
        line->put_MaxSeekTime(spanOf(movable ? length : at));
        line->put_Position(spanOf(at));
        if (now.rate > 0 && std::isfinite(now.rate)) more_->put_PlaybackRate(now.rate);
        more_->UpdateTimelineProperties(line.Get());
    }

    ComPtr<media::ISystemMediaTransportControls> controls_;
    ComPtr<media::ISystemMediaTransportControls2> more_;
    HWND window_ = nullptr;
    bool warned_ = false;
    bool described_ = false;            // the display says the four below
    std::string title_, artist_, album_, artwork_;
};

}  // namespace

void showNowPlaying(const NowPlaying& now) {
    // Never destroyed: at exit COM may be gone before it.
    static auto* controls = new Controls();
    controls->show(now);
}

}  // namespace bro::platform::desktop
