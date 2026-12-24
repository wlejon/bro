// Control Center's Now Playing and the media keys (desktop_now_playing.h).
// macOS gives both to the app that last said it plays something and takes
// at least one remote command.
#include "platform/desktop_now_playing.h"

#import <AppKit/AppKit.h>
#import <MediaPlayer/MediaPlayer.h>

namespace bro::platform::desktop {

namespace {

MPRemoteCommand* commandOf(MPRemoteCommandCenter* c, MediaAction a) {
    switch (a) {
        case MediaAction::Play: return c.playCommand;
        case MediaAction::Pause: return c.pauseCommand;
        case MediaAction::PlayPause: return c.togglePlayPauseCommand;
        case MediaAction::Stop: return c.stopCommand;
        case MediaAction::Previous: return c.previousTrackCommand;
        case MediaAction::Next: return c.nextTrackCommand;
        case MediaAction::SeekBackward: return c.skipBackwardCommand;
        case MediaAction::SeekForward: return c.skipForwardCommand;
        case MediaAction::SeekTo: return c.changePlaybackPositionCommand;
    }
    return nil;
}

constexpr MediaAction kAll[] = {MediaAction::Play, MediaAction::Pause, MediaAction::PlayPause,
                                MediaAction::Stop, MediaAction::Previous, MediaAction::Next,
                                MediaAction::SeekBackward, MediaAction::SeekForward, MediaAction::SeekTo};

void takeCommands(uint32_t actions) {
    static id targets[std::size(kAll)] = {};
    MPRemoteCommandCenter* center = MPRemoteCommandCenter.sharedCommandCenter;
    for (size_t i = 0; i < std::size(kAll); ++i) {
        const MediaAction a = kAll[i];
        MPRemoteCommand* command = commandOf(center, a);
        const bool want = (actions & mediaActionBit(a)) != 0;
        if (want && !targets[i]) {
            targets[i] = [command addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent* event) {
                double seconds = 0;
                if ([event isKindOfClass:MPChangePlaybackPositionCommandEvent.class])
                    seconds = ((MPChangePlaybackPositionCommandEvent*)event).positionTime;
                else if ([event isKindOfClass:MPSkipIntervalCommandEvent.class])
                    seconds = ((MPSkipIntervalCommandEvent*)event).interval;
                queueMediaCommand({a, seconds});
                return MPRemoteCommandHandlerStatusSuccess;
            }];
        } else if (!want && targets[i]) {
            [command removeTarget:targets[i]];
            targets[i] = nil;
        }
        command.enabled = want;
    }
}

}  // namespace

void showNowPlaying(const NowPlaying& now) {
    @autoreleasepool {
        MPNowPlayingInfoCenter* center = MPNowPlayingInfoCenter.defaultCenter;
        if (!now.active) {
            takeCommands(0);
            center.nowPlayingInfo = nil;
            center.playbackState = MPNowPlayingPlaybackStateStopped;
            return;
        }
        static NSString* artPath = nil;
        static MPMediaItemArtwork* art = nil;
        NSString* path = @(now.artwork.c_str());
        if (![path isEqualToString:artPath]) {
            artPath = path;
            NSImage* image = path.length ? [[NSImage alloc] initWithContentsOfFile:path] : nil;
            art = image ? [[MPMediaItemArtwork alloc] initWithBoundsSize:image.size
                                                          requestHandler:^NSImage*(CGSize) { return image; }]
                        : nil;
        }
        NSMutableDictionary* info = [NSMutableDictionary dictionary];
        const auto text = [&](NSString* key, const std::string& s) {
            NSString* value = s.empty() ? nil : [NSString stringWithUTF8String:s.c_str()];
            if (value) info[key] = value;
        };
        text(MPMediaItemPropertyTitle, now.title);
        text(MPMediaItemPropertyArtist, now.artist);
        text(MPMediaItemPropertyAlbumTitle, now.album);
        if (art) info[MPMediaItemPropertyArtwork] = art;
        if (now.duration > 0) info[MPMediaItemPropertyPlaybackDuration] = @(now.duration);
        else info[MPNowPlayingInfoPropertyIsLiveStream] = @YES;
        info[MPNowPlayingInfoPropertyElapsedPlaybackTime] = @(now.position);
        info[MPNowPlayingInfoPropertyDefaultPlaybackRate] = @1.0;
        info[MPNowPlayingInfoPropertyPlaybackRate] = @(now.playing ? now.rate : 0.0);
        takeCommands(now.actions);
        center.nowPlayingInfo = info;
        center.playbackState = now.playing ? MPNowPlayingPlaybackStatePlaying : MPNowPlayingPlaybackStatePaused;
    }
}

}  // namespace bro::platform::desktop
