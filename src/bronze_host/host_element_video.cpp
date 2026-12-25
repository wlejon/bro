// HTMLMediaElement and HTMLVideoElement: the playback surface over
// layout::ElVideo (src, load/play/pause, currentTime, duration, readyState,
// networkState, volume, rate, loop, the TimeRanges) and the video-only half
// (videoWidth/Height/Rotation, frameRate, stepFrame). The control is created
// lazily on first `src` / `load()`, the way the parser creates it for a
// <video src> in markup. Decorates the classes host_html_interfaces.cpp
// installs; docs/video-api.js is the contract.

#include "bronze_host/host_url_reflect.h"
#include "bronze_host/host_element_video.h"
#include "bronze_host/host_video_picture.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_builder.h"

#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "engine/engine.h"
#include "layout/el_video.h"
#include "video/media_support.h"

#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

static dom::Element* getElement(Value self) {
    HostNodeState* st = hostNodeStateOfValue(self);
    return st ? st->el : nullptr;
}

static layout::ElVideo* getVideoControl(dom::Element* el, bool createIfMissing = false) {
    if (!el) return nullptr;
    if (auto* v = el->videoControl()) return v;
    if (createIfMissing && (el->tagName() == "VIDEO" || el->tagName() == "video" ||
                            el->tagName() == "AUDIO" || el->tagName() == "audio")) {
        if (auto* eng = hostEngine()) {
            auto ctrl = std::make_unique<layout::ElVideo>(eng->renderer());
            ctrl->setElement(el);
            ctrl->setAudioEngine(eng->audioEngine());
            el->setVideoControl(std::move(ctrl));
            return el->videoControl();
        }
    }
    return nullptr;
}

static void fireMediaEvent(dom::Element* el, const char* type) {
    if (!el) return;
    dom::Event evt(type, false, false);
    evt.setIsTrusted(true);
    dom::dispatchDomEvent(el, evt);
}

} // namespace

Value makeTimeRanges(std::vector<std::pair<double, double>> ranges) {
    ObjectBuilder obj;
    obj.set("length", ev::fromDouble(static_cast<double>(ranges.size())));
    const auto all = std::make_shared<const std::vector<std::pair<double, double>>>(std::move(ranges));
    const auto side = [&](const char* name, bool end) {
        obj.def(name, 1, [all, end](Value, std::span<const Value> a) -> Value {
            const double at = a.empty() || !ev::isNumber(a[0]) ? -1.0 : ev::toDouble(a[0]);
            if (!(at >= 0.0 && at < static_cast<double>(all->size())))
                return ev::throwValue(hostMakeDomError("IndexSizeError", "Index is out of range."));
            const auto& range = (*all)[static_cast<size_t>(at)];
            return ev::fromDouble(end ? range.second : range.first);
        });
    };
    side("start", false);
    side("end", true);
    return obj.get();
}

std::shared_ptr<broaudio::MediaElementOutput> mediaElementOutputOf(Value element) {
    auto* v = getVideoControl(getElement(element), true);
    return v ? v->graphOutput() : nullptr;
}

layout::ElVideo* mediaControlOf(Value element, bool create) { return getVideoControl(getElement(element), create); }

bool setMediaSource(dom::Element* el,const std::string& src) {
    if (!el || (el->tagName() != "VIDEO" && el->tagName() != "video" && el->tagName() != "AUDIO" && el->tagName() != "audio")) return false;
    // Once the element has a control, Element::setAttribute starts the load of
    // a changed value; a control made here, or the same value again, needs telling.
    const bool hadControl = el->videoControl() != nullptr;
    const bool same = el->hasAttribute("src") && el->getAttribute("src") == src;
    el->setAttribute("src", src);
    auto* v = getVideoControl(el, true);
    if (v && !src.empty() && (!hadControl || same)) v->load(src);
    return true;
}

void seekMedia(dom::Element* el, double seconds) {
    auto* v = el ? el->videoControl() : nullptr;
    if (!v || v->live()) return;
    fireMediaEvent(el, "seeking");
    v->seekTo(seconds);
    fireMediaEvent(el, "seeked");
    fireMediaEvent(el, "timeupdate");
}

void decorateMediaProto(ObjectBuilder& b) {
    // Methods
    b.def("play", 0, [](Value self, std::span<const Value>) -> Value {
        auto* el = getElement(self);
        // Rooted: making the DOMException, and the 'play' event, allocate.
        ev::Persistent p(ev::createPromise());
        auto reject = [&p](const char* msg) {
            ev::Persistent err(hostMakeDomError("NotSupportedError", msg));
            ev::rejectPromise(p.get(), err.get());
            return p.get();
        };
        if (!el) return reject("The element has no supported sources.");
        const bool live = el->videoControl() && el->videoControl()->live();
        const std::string src = layout::ElVideo::sourceOf(el);
        if (src.empty() && !live) return reject("The element has no supported sources.");
        auto* v = getVideoControl(el, true);
        if (!v) return reject("Failed to create media pipeline.");
        // A source the last load could not open stays unplayable until the
        // next load; retrying it here would fire a second `error`.
        if (v->isFetching()) {
            if (!v->isPlaying()) {
                v->play();
                fireMediaEvent(el, "play");
            }
            ev::resolvePromise(p.get(), ev::undefined());
            return p.get();
        }
        if (!v->hasPipeline() && v->errorCode() != 0)
            return reject("The element has no supported sources.");
        if (!v->hasPipeline()) {
            if (!v->load(src)) return reject("The media resource failed to load.");
            if (v->isFetching()) v->play();
        }
        bool wasPaused = !v->isPlaying();
        v->play();
        if (wasPaused) fireMediaEvent(el, "play");
        ev::resolvePromise(p.get(), ev::undefined());
        return p.get();
    });

    b.def("pause", 0, [](Value self, std::span<const Value>) -> Value {
        auto* el = getElement(self);
        if (el) {
            if (auto* v = el->videoControl()) {
                bool wasPlaying = v->isPlaying();
                v->pause();
                if (wasPlaying) fireMediaEvent(el, "pause");
            }
        }
        return ev::undefined();
    });

    b.def("load", 0, [](Value self, std::span<const Value>) -> Value {
        auto* el = getElement(self);
        if (!el) return ev::undefined();
        auto* v = getVideoControl(el, true);
        if (!v || v->live()) return ev::undefined();   // a stream has no beginning to go back to
        const std::string src = layout::ElVideo::sourceOf(el);
        // Always runs the load algorithm: with no src that is just the reset
        // (and `emptied` if something was loaded).
        if (!src.empty()) v->load(src);
        else v->unload();
        return ev::undefined();
    });

    b.def("canPlayType", 1, [](Value, std::span<const Value> a) -> Value {
        if (a.empty()) return ev::fromUtf8("");
        std::string mime = ev::toUtf8(a[0]);
        return ev::fromUtf8(bro::video::canPlayType(mime));
    });

    // Accessors
    b.accessor("src",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (!el) return ev::fromUtf8("");
            return ev::fromUtf8(reflectedUrl(el, "src"));
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* el = getElement(self);
            if (!el) return ev::undefined();
            std::string s = a.empty() || ev::isUndefined(a[0]) ? "" : ev::toUtf8(a[0]);
            setMediaSource(el, s);
            return ev::undefined();
        });

    // HTMLMediaElement.error: null, or a MediaError-shaped object for the
    // source the last load could not open.
    b.accessor("error",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            auto* v = el ? el->videoControl() : nullptr;
            if (!v || v->errorCode() == 0) return ev::null();
            ObjectBuilder err;
            err.set("code", ev::fromDouble(v->errorCode()));
            err.set("message", ev::fromUtf8(v->errorMessage()));
            err.set("MEDIA_ERR_ABORTED", ev::fromDouble(1));
            err.set("MEDIA_ERR_NETWORK", ev::fromDouble(2));
            err.set("MEDIA_ERR_DECODE", ev::fromDouble(3));
            err.set("MEDIA_ERR_SRC_NOT_SUPPORTED", ev::fromDouble(4));
            return err.get();
        }, nullptr);

    b.accessor("currentSrc",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (!el) return ev::fromUtf8("");
            if (auto* v = el->videoControl()) {
                return ev::fromUtf8(v->currentSrc());
            }
            return ev::fromUtf8("");
        }, nullptr);

    b.accessor("currentTime",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            double t = 0.0;
            if (el) {
                if (auto* v = el->videoControl()) t = v->currentTime();
            }
            return ev::fromDouble(t);
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* el = getElement(self);
            if (!el || a.empty()) return ev::undefined();
            seekMedia(el, ev::toDouble(a[0]));
            return ev::undefined();
        });

    b.accessor("duration",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (!el) return ev::fromDouble(std::numeric_limits<double>::quiet_NaN());
            auto* v = el->videoControl();
            if (!v || !v->hasPipeline()) return ev::fromDouble(std::numeric_limits<double>::quiet_NaN());
            return ev::fromDouble(v->duration());
        }, nullptr);

    b.accessor("paused",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (!el) return ev::fromBool(true);
            if (auto* v = el->videoControl()) return ev::fromBool(!v->isPlaying());
            return ev::fromBool(true);
        }, nullptr);

    b.accessor("ended",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (!el) return ev::fromBool(false);
            if (auto* v = el->videoControl()) return ev::fromBool(v->isEnded());
            return ev::fromBool(false);
        }, nullptr);

    b.accessor("seeking",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (!el) return ev::fromBool(false);
            if (auto* v = el->videoControl()) return ev::fromBool(v->isSeeking());
            return ev::fromBool(false);
        }, nullptr);

    b.accessor("readyState",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (!el) return ev::fromDouble(0);
            auto* v = el->videoControl();
            if (!v || !v->hasPipeline()) return ev::fromDouble(0);
            if (v->isReady()) return ev::fromDouble(4);
            if (v->live()) return ev::fromDouble(0);
            return ev::fromDouble(1);
        }, nullptr);

    b.accessor("networkState",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (!el) return ev::fromDouble(0);
            if (el->videoControl() && el->videoControl()->live()) return ev::fromDouble(2);
            const std::string src = layout::ElVideo::sourceOf(el);
            if (src.empty()) return ev::fromDouble(0);
            auto* v = el->videoControl();
            if (v && v->isFetching()) return ev::fromDouble(2);
            if (v && v->hasPipeline()) return ev::fromDouble(1);
            return ev::fromDouble(3);
        }, nullptr);

    b.accessor("volume",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (!el) return ev::fromDouble(1.0);
            if (auto* v = el->videoControl()) return ev::fromDouble(v->volume());
            return ev::fromDouble(1.0);
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* el = getElement(self);
            if (!el || a.empty()) return ev::undefined();
            auto* v = getVideoControl(el, true);
            if (!v) return ev::undefined();
            double d = ev::toDouble(a[0]);
            double prev = v->volume();
            v->setVolume(d);
            if (v->volume() != prev) fireMediaEvent(el, "volumechange");
            return ev::undefined();
        });

    b.accessor("muted",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (!el) return ev::fromBool(false);
            if (auto* v = el->videoControl()) return ev::fromBool(v->muted());
            return ev::fromBool(el->hasAttribute("muted"));
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* el = getElement(self);
            if (!el || a.empty()) return ev::undefined();
            bool b = ev::toBool(a[0]);
            if (b) el->setAttribute("muted", "");
            else el->removeAttribute("muted");
            auto* v = getVideoControl(el, true);
            if (!v) return ev::undefined();
            bool prev = v->muted();
            v->setMuted(b);
            if (v->muted() != prev) fireMediaEvent(el, "volumechange");
            return ev::undefined();
        });

    b.accessor("defaultMuted",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            return ev::fromBool(el && el->hasAttribute("muted"));
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* el = getElement(self);
            if (!el || a.empty()) return ev::undefined();
            if (ev::toBool(a[0])) el->setAttribute("muted", "");
            else el->removeAttribute("muted");
            return ev::undefined();
        });

    b.accessor("playbackRate",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (!el) return ev::fromDouble(1.0);
            if (auto* v = el->videoControl()) return ev::fromDouble(v->playbackRate());
            return ev::fromDouble(1.0);
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* el = getElement(self);
            if (!el || a.empty()) return ev::undefined();
            auto* v = getVideoControl(el, true);
            if (!v) return ev::undefined();
            double d = ev::toDouble(a[0]);
            double prev = v->playbackRate();
            v->setPlaybackRate(d);
            if (v->playbackRate() != prev) fireMediaEvent(el, "ratechange");
            return ev::undefined();
        });

    b.accessor("defaultPlaybackRate",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (!el) return ev::fromDouble(1.0);
            if (auto* v = el->videoControl()) return ev::fromDouble(v->defaultPlaybackRate());
            return ev::fromDouble(1.0);
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* el = getElement(self);
            if (!el || a.empty()) return ev::undefined();
            if (auto* v = getVideoControl(el, true)) v->setDefaultPlaybackRate(ev::toDouble(a[0]));
            return ev::undefined();
        });

    b.accessor("loop",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            return ev::fromBool(el && el->hasAttribute("loop"));
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* el = getElement(self);
            if (!el || a.empty()) return ev::undefined();
            bool b = ev::toBool(a[0]);
            if (b) el->setAttribute("loop", "");
            else el->removeAttribute("loop");
            if (auto* v = el->videoControl()) v->setLoopEnabled(b);
            return ev::undefined();
        });

    b.accessor("autoplay",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            return ev::fromBool(el && el->hasAttribute("autoplay"));
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* el = getElement(self);
            if (!el || a.empty()) return ev::undefined();
            if (ev::toBool(a[0])) el->setAttribute("autoplay", "");
            else el->removeAttribute("autoplay");
            return ev::undefined();
        });

    b.accessor("controls",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            return ev::fromBool(el && el->hasAttribute("controls"));
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* el = getElement(self);
            if (!el || a.empty()) return ev::undefined();
            if (ev::toBool(a[0])) el->setAttribute("controls", "");
            else el->removeAttribute("controls");
            return ev::undefined();
        });

    b.accessor("preload",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (!el) return ev::fromUtf8("metadata");
            std::string p = el->getAttribute("preload");
            return ev::fromUtf8(p.empty() ? "metadata" : p);
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* el = getElement(self);
            if (!el || a.empty()) return ev::undefined();
            el->setAttribute("preload", ev::toUtf8(a[0]));
            return ev::undefined();
        });

    b.accessor("buffered",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            auto* v = el ? el->videoControl() : nullptr;
            return makeTimeRanges(v ? v->bufferedRanges() : std::vector<std::pair<double, double>>{});
        }, nullptr);

    b.accessor("seekable",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            auto* v = el ? el->videoControl() : nullptr;
            return makeTimeRanges(v ? v->seekableRanges() : std::vector<std::pair<double, double>>{});
        }, nullptr);

    b.accessor("played",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            auto* v = el ? el->videoControl() : nullptr;
            if (!v || !v->hasPipeline() || v->currentTime() <= 0.0) return makeTimeRanges({});
            return makeTimeRanges({{0.0, v->currentTime()}});
        }, nullptr);
}

void decorateVideoProto(ObjectBuilder& b) {
    decorateVideoFrameCallbacks(b);
    b.accessor("videoWidth",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (el) {
                if (auto* v = el->videoControl()) return ev::fromDouble(v->videoWidth());
            }
            return ev::fromDouble(0);
        }, nullptr);

    b.accessor("videoHeight",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (el) {
                if (auto* v = el->videoControl()) return ev::fromDouble(v->videoHeight());
            }
            return ev::fromDouble(0);
        }, nullptr);

    b.accessor("videoRotation",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (el) {
                if (auto* v = el->videoControl()) return ev::fromDouble(v->videoRotation());
            }
            return ev::fromDouble(0);
        }, nullptr);

    b.accessor("frameRate",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            double r = 0.0;
            if (el) {
                if (auto* v = el->videoControl()) r = v->frameRate();
            }
            return ev::fromDouble(r);
        }, nullptr);

    b.accessor("width",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (!el || !el->hasAttribute("width")) return ev::fromDouble(0);
            return ev::fromDouble(std::atoi(el->getAttribute("width").c_str()));
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* el = getElement(self);
            if (el && !a.empty()) {
                el->setAttribute("width", std::to_string(satCast<int>(ev::toDouble(a[0]))));
            }
            return ev::undefined();
        });

    b.accessor("height",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            if (!el || !el->hasAttribute("height")) return ev::fromDouble(0);
            return ev::fromDouble(std::atoi(el->getAttribute("height").c_str()));
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* el = getElement(self);
            if (el && !a.empty()) {
                el->setAttribute("height", std::to_string(satCast<int>(ev::toDouble(a[0]))));
            }
            return ev::undefined();
        });

    b.accessor("poster",
        [](Value self, std::span<const Value>) -> Value {
            auto* el = getElement(self);
            return el ? ev::fromUtf8(el->getAttribute("poster")) : ev::fromUtf8("");
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* el = getElement(self);
            if (el && !a.empty()) el->setAttribute("poster", ev::toUtf8(a[0]));
            return ev::undefined();
        });

    // fastSeek(t): HTMLMediaElement's approximate seek, to the keyframe at or
    // before `t` (bro's currentTime setter is exact, decoding on from there).
    b.def("fastSeek", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* el = getElement(self);
        if (!el || a.empty()) return ev::undefined();
        auto* v = el->videoControl();
        if (!v) return ev::undefined();
        fireMediaEvent(el, "seeking");
        v->fastSeek(ev::toDouble(a[0]));
        fireMediaEvent(el, "seeked");
        fireMediaEvent(el, "timeupdate");
        return ev::undefined();
    });

    b.def("stepFrame", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* el = getElement(self);
        if (!el) return ev::fromDouble(0);
        auto* v = el->videoControl();
        if (!v) return ev::fromDouble(0);

        int32_t frames = 1;
        if (!a.empty() && !ev::isUndefined(a[0])) {
            frames = satCast<int32_t>(ev::toDouble(a[0]));
        }
        fireMediaEvent(el, "seeking");
        const int moved = v->stepFrame(frames);
        fireMediaEvent(el, "seeked");
        if (moved) fireMediaEvent(el, "timeupdate");
        return ev::fromDouble(moved);
    });
}

}  // namespace bro::bronze_host
