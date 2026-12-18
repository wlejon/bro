// Agent-control screen recording (docs/agent-control.md): `record <seconds>
// <dir>` keeps every composited frame for a while — scaled down, copied out
// of the scanout buffer by the GPU as part of the frame (render/
// scanout_capture.h) — together with the vblank each landed on, then writes
// a directory a tool can read without watching a video:
//
//   frames/NNNNN.png   every presented frame
//   frames.ffconcat    the frames with their on-screen durations, for ffmpeg
//                      (bro-ctl record makes video.mp4 from it)
//   contact.png        a contact sheet of the frames around the motion,
//                      labelled with their vblank gaps; a repeated frame is
//                      outlined red, one that followed a missed vblank amber
//   timeline.json      per frame: vblank time and counter, gap, how much of
//                      the picture changed and where, plus the flight
//                      recorder's records and summary for the same window
//   summary.txt        the pacing in a few lines
//
// Under DRM the frames are the scanout's, each with the vblank it landed on.
// A windowed bro (Windows, macOS, X11/Wayland clients) records what its
// presenter read back from each swapchain present (the control socket keeps
// that readback on), stamped with the time the frame loop saw it: the
// window system's compositor, not bro, decides the vblank there, so gaps are
// measured against the refresh period rather than counted.

#include "broaudio/engine.h"
#include "engine/audio_timeline.h"
#include "engine/control.h"
#include "engine/control_helpers.h"
#include "engine/control_record_audio.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/frame_trace.h"
#include "platform/window.h"
#include "render/system_font_mgr.h"
#include "render/vulkan_presenter.h"
#include "util/json_out.h"
#include "util/log.h"
#include "util/time.h"

#ifdef __linux__
#include "render/kms_direct_presenter.h"
#include "render/scanout_capture.h"
#endif

#include "broimage/encode.h"

#include <include/core/SkCanvas.h>
#include <include/core/SkFont.h>
#include <include/core/SkImage.h>
#include <include/core/SkPaint.h>
#include <include/core/SkPixmap.h>
#include <include/core/SkSurface.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <thread>

namespace bro::engine {

namespace {

struct CapturedFrame {
    std::vector<uint8_t> rgba;
    double vblankMs = 0;
    uint32_t seq = 0;
    uint64_t frame = 0;
    // Filled at write time.
    double diff = 0;        // mean |delta| per channel, 0..255
    double changed = 0;     // fraction of pixels that changed visibly
    int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;  // bounding box of the change
    int gap = 1;            // vblanks since the previous frame
};

struct Recording {
    std::string dir;
    double startMs = 0, durationMs = 0;
    uint32_t width = 0, height = 0;
    double scale = 0.5;
    size_t maxFrames = 0;
    std::vector<CapturedFrame> frames;
    ControlCallPtr call;
    bool overflow = false;
    uint64_t lastSerial = 0;  // windowed/headless: the presenter's last read-back present
    double lastVblankMs = 0;
    bool audioStarted = false;
    bool steppedHeadless = false;
    double steppedEpochWallMs = 0;
    double steppedEpochAudioSec = 0;
    broaudio::MonitorCapture audioCap;
    broaudio::LimiterStats limiterDelta;
    std::string audioBackend;
    double totalPlayoutLatencyMs = 0;
    double limiterLookaheadMs = 0;
    std::vector<AvSyncTraceEntry> syncTrace;
#ifdef __linux__
    std::unique_ptr<render::ScanoutCapture> capture;
#endif
};

}  // namespace

struct ControlRecorder {
    static std::shared_ptr<void>& activeSlot(Engine& e) { return e.impl().record_.active; }
    static std::shared_ptr<void>& inlineSlot(Engine& e) { return e.impl().record_.inlineRec; }
    static std::shared_ptr<Recording> inlineRec(Engine& e) {
        return std::static_pointer_cast<Recording>(inlineSlot(e));
    }
};

namespace {

void startAudioCapture(Engine& e, Recording& r, double maxSeconds) {
    if (r.audioStarted) return;
    if (broaudio::Engine* a = e.existingAudioEngine()) {
        a->resetLimiterStats();
        a->startMonitorTap(std::max(2.0, maxSeconds + 2.0));
        r.audioStarted = true;
        r.steppedEpochAudioSec = a->currentTime();
    }
}

void stopAudioCapture(Engine& e, Recording& r) {
    if (broaudio::Engine* a = e.existingAudioEngine()) {
        if (r.audioStarted) a->stopMonitorTap(r.audioCap);
        r.limiterDelta = a->limiterStats();
        r.audioBackend = a->audioBackendName() ? a->audioBackendName() : "";
        r.totalPlayoutLatencyMs = a->totalPlayoutLatencySeconds() * 1000.0;
        r.limiterLookaheadMs = a->limiterLookaheadSeconds() * 1000.0;
    }
    if (const AudioTimeline* tl = e.existingAudioTimeline()) {
        r.syncTrace = tl->recentTrace(256);
    }
}

// Visible change between two frames, on a 4-px grid.
void measureChange(const CapturedFrame& prev, CapturedFrame& cur, uint32_t w, uint32_t h) {
    double sum = 0;
    size_t samples = 0, changed = 0;
    int bx0 = static_cast<int>(w), by0 = static_cast<int>(h), bx1 = -1, by1 = -1;
    for (uint32_t y = 0; y < h; y += 4) {
        const uint8_t* a = prev.rgba.data() + static_cast<size_t>(y) * w * 4;
        const uint8_t* b = cur.rgba.data() + static_cast<size_t>(y) * w * 4;
        for (uint32_t x = 0; x < w; x += 4) {
            int d = 0;
            for (int c = 0; c < 3; ++c) d = std::max(d, std::abs(int(a[x * 4 + c]) - int(b[x * 4 + c])));
            sum += d;
            ++samples;
            if (d > 6) {
                ++changed;
                bx0 = std::min(bx0, static_cast<int>(x));
                by0 = std::min(by0, static_cast<int>(y));
                bx1 = std::max(bx1, static_cast<int>(x));
                by1 = std::max(by1, static_cast<int>(y));
            }
        }
    }
    cur.diff = samples ? sum / samples : 0;
    cur.changed = samples ? static_cast<double>(changed) / samples : 0;
    if (bx1 >= 0) {
        cur.bx0 = bx0;
        cur.by0 = by0;
        cur.bx1 = std::min<int>(bx1 + 4, w);
        cur.by1 = std::min<int>(by1 + 4, h);
    }
}

// A stall: no change while the frames around it (within 3) changed.
bool isStall(const std::vector<CapturedFrame>& F, size_t i) {
    if (i == 0 || F[i].changed > 0) return false;
    bool before = false, after = false;
    for (size_t b = i; b-- > 1 && i - b <= 3;)
        if (F[b].changed > 0) before = true;
    for (size_t a = i + 1; a < F.size() && a - i <= 3; ++a)
        if (F[a].changed > 0) after = true;
    return before && after;
}

// The contact sheet: up to `count` frames from `first`, 6 to a row, each
// cropped to `crop` (the region that moved), with a synchronized ear-arrival
// stereo oscilloscope strip directly underneath each frame when audio was captured.
bool writeContactSheet(const Recording& r, const RecordAudioAnalysis& audio, double refreshMs,
                       size_t first, size_t count, SkIRect crop, const std::string& path) {
    const int cols = 6;
    const int tw = 300;
    const int th = static_cast<int>(std::lround(tw * double(crop.height()) / crop.width()));
    const int label = 18;
    const int waveH = audio.present ? 44 : 0;
    const int waveGap = audio.present ? 2 : 0;
    const int tileH = label + th + waveGap + waveH;
    const int rows = static_cast<int>((count + cols - 1) / cols);
    const int W = cols * (tw + 6) + 6, H = rows * (tileH + 6) + 6;
    sk_sp<SkSurface> surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(W, H));
    if (!surf) return false;
    SkCanvas* c = surf->getCanvas();
    c->clear(SkColorSetRGB(24, 24, 28));
    sk_sp<SkTypeface> tf;
    if (SkFontMgr* mgr = render::systemFontMgr()) tf = mgr->matchFamilyStyle("monospace", SkFontStyle());
    SkFont font(tf, 13);
    SkFont waveFont(tf, 11);
    SkPaint text;
    text.setColor(SK_ColorWHITE);
    text.setAntiAlias(true);
    const double effRefresh = refreshMs > 0.5 ? refreshMs : (1000.0 / 60.0);
    for (size_t k = 0; k < count; ++k) {
        const size_t idx = first + k;
        const CapturedFrame& f = r.frames[idx];
        const int col = static_cast<int>(k % cols), row = static_cast<int>(k / cols);
        const float x = 6 + col * (tw + 6.0f), y = 6 + row * (tileH + 6.0f);
        SkImageInfo info = SkImageInfo::Make(r.width, r.height, kRGBA_8888_SkColorType, kOpaque_SkAlphaType);
        SkPixmap pm(info, f.rgba.data(), r.width * 4);
        sk_sp<SkImage> img = SkImages::RasterFromPixmapCopy(pm);
        if (img)
            c->drawImageRect(img, SkRect::Make(crop), SkRect::MakeXYWH(x, y + label, tw, th),
                             SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kNone), nullptr,
                             SkCanvas::kStrict_SrcRectConstraint);
        const bool repeat = isStall(r.frames, idx);
        const bool late = f.gap > 1;
        if (repeat || late) {
            SkPaint border;
            border.setStyle(SkPaint::kStroke_Style);
            border.setStrokeWidth(3);
            border.setColor(repeat ? SkColorSetRGB(240, 60, 60) : SkColorSetRGB(250, 180, 40));
            c->drawRect(SkRect::MakeXYWH(x + 1.5f, y + label + 1.5f, tw - 3, th - 3), border);
        }
        char buf[96];
        const double t = f.vblankMs - r.frames[0].vblankMs;
        std::snprintf(buf, sizeof(buf), "#%zu +%.1fms%s%s", idx, t,
                      late ? (std::string(" gap ") + std::to_string(f.gap)).c_str() : "", repeat ? " STALL" : "");
        c->drawString(buf, x, y + 13, font, text);
        if (audio.present) {
            const double segStart = f.vblankMs;
            const double segEnd = (idx + 1 < r.frames.size()) ? r.frames[idx + 1].vblankMs : (segStart + effRefresh);
            const RecordFrameAudio* fa = idx < audio.perFrame.size() ? &audio.perFrame[idx] : nullptr;
            drawFrameWaveformStrip(c, x, y + label + th + waveGap, static_cast<float>(tw), static_cast<float>(waveH),
                                   audio, fa, segStart, segEnd, waveFont);
        }
    }
    SkPixmap out;
    if (!surf->peekPixels(&out)) return false;
    // N32 is BGRA on little-endian Linux; encode wants RGBA.
    std::vector<uint8_t> rgba(static_cast<size_t>(W) * H * 4);
    for (int yy = 0; yy < H; ++yy) {
        const uint8_t* src = static_cast<const uint8_t*>(out.addr(0, yy));
        uint8_t* dst = rgba.data() + static_cast<size_t>(yy) * W * 4;
        for (int xx = 0; xx < W; ++xx) {
            if (out.colorType() == kBGRA_8888_SkColorType) {
                dst[xx * 4 + 0] = src[xx * 4 + 2];
                dst[xx * 4 + 1] = src[xx * 4 + 1];
                dst[xx * 4 + 2] = src[xx * 4 + 0];
            } else {
                std::copy(src + xx * 4, src + xx * 4 + 3, dst + xx * 4);
            }
            dst[xx * 4 + 3] = 255;
        }
    }
    return broimage::encode_png_file(path, rgba.data(), W, H, 4);
}

// Off the engine thread: everything that is files.
void writeRecording(std::shared_ptr<Recording> r, double refreshMs, std::string traceSummary,
                    std::string traceText, std::string traceFrames) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(fs::path(r->dir) / "frames", ec);
    if (ec) {
        if (r->call) r->call->fail("cannot create " + r->dir + ": " + ec.message());
        return;
    }

    const uint32_t w = r->width, h = r->height;
    auto& F = r->frames;
    std::vector<double> vblanks;
    vblanks.reserve(F.size());
    for (size_t i = 0; i < F.size(); ++i) {
        vblanks.push_back(F[i].vblankMs);
        if (i > 0) {
            measureChange(F[i - 1], F[i], w, h);
            if (F[i].seq && F[i - 1].seq) F[i].gap = static_cast<int>(F[i].seq - F[i - 1].seq);
            else if (refreshMs > 0) F[i].gap = static_cast<int>(std::lround((F[i].vblankMs - F[i - 1].vblankMs) / refreshMs));
        }
    }

    const RecordAudioAnalysis audio = analyzeRecordedAudio(
        r->audioCap, r->steppedHeadless, r->steppedEpochWallMs, r->steppedEpochAudioSec,
        r->audioBackend, r->totalPlayoutLatencyMs, r->limiterLookaheadMs, r->limiterDelta,
        vblanks, refreshMs, r->syncTrace);
    if (audio.present) {
        writeStereoWav16((fs::path(r->dir) / "audio.wav").string(), audio.alignedStereo, audio.sampleRate);
    }

    // PNGs, in parallel.
    std::atomic<size_t> next{0};
    std::vector<std::thread> workers;
    const unsigned n = std::max(2u, std::min(8u, std::thread::hardware_concurrency()));
    for (unsigned t = 0; t < n; ++t) {
        workers.emplace_back([&] {
            for (size_t i; (i = next.fetch_add(1)) < F.size();) {
                // BGRX as captured -> RGBA.
                uint8_t* p = F[i].rgba.data();
                for (size_t k = 0, n = static_cast<size_t>(w) * h; k < n; ++k) {
                    std::swap(p[k * 4 + 0], p[k * 4 + 2]);
                    p[k * 4 + 3] = 255;
                }
                char name[32];
                std::snprintf(name, sizeof(name), "%05zu.png", i);
                broimage::encode_png_file((fs::path(r->dir) / "frames" / name).string(), F[i].rgba.data(),
                                          static_cast<int>(w), static_cast<int>(h), 4);
            }
        });
    }
    for (auto& t : workers) t.join();

    // ffconcat: each frame for as long as it was on screen.
    {
        std::ofstream ff(fs::path(r->dir) / "frames.ffconcat");
        ff << "ffconcat version 1.0\n";
        for (size_t i = 0; i < F.size(); ++i) {
            const double dur = (i + 1 < F.size()) ? std::max(1, F[i + 1].gap) * refreshMs : refreshMs;
            char line[96];
            std::snprintf(line, sizeof(line), "file frames/%05zu.png\nduration %.6f\n", i, dur / 1000.0);
            ff << line;
        }
        if (!F.empty()) {
            char line[64];
            std::snprintf(line, sizeof(line), "file frames/%05zu.png\n", F.size() - 1);
            ff << line;
        }
    }

    // The contact sheet: from just before the first visual change (or audio
    // onset), up to 48 frames, cropped to the region that changed (with a
    // margin), so the motion and oscilloscope waveform are both big enough to see.
    size_t first = 0;
    bool haveFirst = false;
    for (size_t i = 1; i < F.size(); ++i)
        if (F[i].changed > 0) {
            first = i > 2 ? i - 2 : 0;
            haveFirst = true;
            break;
        }
    if (!audio.onsets.empty() && audio.onsets.front().frameIndex >= 0) {
        const size_t af = static_cast<size_t>(audio.onsets.front().frameIndex);
        const size_t cand = af > 2 ? af - 2 : 0;
        if (!haveFirst || cand < first) first = cand;
    }
    const size_t count = std::min<size_t>(48, F.size() - first);
    SkIRect crop = SkIRect::MakeEmpty();
    for (size_t i = first; i < first + count; ++i)
        if (F[i].bx1 > F[i].bx0) crop.join(SkIRect::MakeLTRB(F[i].bx0, F[i].by0, F[i].bx1, F[i].by1));
    if (crop.isEmpty() || crop.width() * crop.height() > static_cast<int>(w * h) * 3 / 4) {
        crop = SkIRect::MakeWH(static_cast<int>(w), static_cast<int>(h));
    } else {
        crop.outset(24, 24);
        if (!crop.intersect(SkIRect::MakeWH(static_cast<int>(w), static_cast<int>(h))))
            crop = SkIRect::MakeWH(static_cast<int>(w), static_cast<int>(h));
        // Not narrower than 16:9 tall strips need: at least a third of the width.
        if (crop.width() < static_cast<int>(w) / 3) crop.outset((static_cast<int>(w) / 3 - crop.width()) / 2, 0);
        if (!crop.intersect(SkIRect::MakeWH(static_cast<int>(w), static_cast<int>(h))))
            crop = SkIRect::MakeWH(static_cast<int>(w), static_cast<int>(h));
    }
    if (count) writeContactSheet(*r, audio, refreshMs, first, count, crop, (fs::path(r->dir) / "contact.png").string());

    // timeline.json + summary.txt
    size_t repeats = 0, late = 0, missed = 0, moving = 0;
    {
        util::JsonOut j;
        j.beginObject();
        j.key("width").integer(w).key("height").integer(h).key("scale").number(r->scale);
        j.key("refreshMs").number(refreshMs);
        j.key("startMs").number(F.empty() ? 0 : F.front().vblankMs);
        j.key("truncated").boolean(r->overflow);
        j.key("contactSheetFirst").integer(static_cast<int64_t>(first));
        j.key("contactSheetCrop").beginArray().integer(crop.x()).integer(crop.y()).integer(crop.width());
        j.integer(crop.height()).endArray();
        j.key("frames").beginArray();
        for (size_t i = 0; i < F.size(); ++i) {
            const auto& f = F[i];
            j.beginObject();
            j.key("i").integer(static_cast<int64_t>(i));
            j.key("t").number(f.vblankMs - F.front().vblankMs, 2);
            j.key("vblankMs").number(f.vblankMs, 3);
            j.key("seq").integer(f.seq);
            j.key("gap").integer(f.gap);
            j.key("frame").integer(static_cast<int64_t>(f.frame));
            j.key("diff").number(f.diff, 2);
            j.key("changed").number(f.changed, 4);
            if (f.bx1 > f.bx0) {
                j.key("changeBox").beginArray().integer(f.bx0).integer(f.by0).integer(f.bx1 - f.bx0);
                j.integer(f.by1 - f.by0).endArray();
            }
            if (audio.present && i < audio.perFrame.size()) {
                const auto& fa = audio.perFrame[i];
                j.key("audioRms").number(fa.rms, 5);
                j.key("audioPeak").number(fa.peak, 5);
                j.key("audioDc").number(fa.dc, 5);
                if (fa.glitches > 0) j.key("audioGlitches").integer(fa.glitches);
                if (fa.clipped) j.key("audioClipped").boolean(true);
                if (fa.limiting) j.key("audioLimiting").boolean(true);
                if (!fa.onsetRelMs.empty()) {
                    j.key("audioOnsetsMs").beginArray();
                    for (double om : fa.onsetRelMs) j.number(om, 2);
                    j.endArray();
                }
            }
            j.endObject();
            if (i > 0) {
                if (f.gap > 1) {
                    ++late;
                    missed += f.gap - 1;
                }
                if (f.changed > 0) ++moving;
                // A repeat that matters: the picture stood still for a
                // frame while it was moving before and after.
                if (isStall(F, i)) ++repeats;
            }
        }
        j.endArray();
        appendAudioJson(j, audio);
        j.key("trace").raw(traceSummary.empty() ? "null" : traceSummary);
        j.key("records").raw(traceFrames.empty() ? "null" : traceFrames);
        j.endObject();
        std::ofstream(fs::path(r->dir) / "timeline.json") << j.str();
    }
    char head[512];
    std::snprintf(head, sizeof(head),
                  "%zu frames presented over %.0f ms (%ux%u, refresh %.3f ms)\n"
                  "frames that changed: %zu; stalls (a frame that repeated its predecessor mid-motion): %zu\n"
                  "presents after a missed vblank: %zu (%zu vblanks missed)%s\n\n",
                  F.size(), F.empty() ? 0.0 : F.back().vblankMs - F.front().vblankMs, w, h, refreshMs, moving,
                  repeats, late, missed, r->overflow ? "\n(stopped early: memory cap)" : "");
    std::string summary =
        std::string(head) + "flight recorder for the same window:\n" + traceText + formatAudioSummary(audio);
    std::ofstream(fs::path(r->dir) / "summary.txt") << summary;

    if (r->call) {
        util::JsonOut j;
        j.beginObject();
        j.key("dir").string(r->dir);
        j.key("frames").integer(static_cast<int64_t>(F.size()));
        j.key("changed").integer(static_cast<int64_t>(moving));
        j.key("stalls").integer(static_cast<int64_t>(repeats));
        j.key("latePresents").integer(static_cast<int64_t>(late));
        j.key("missedVblanks").integer(static_cast<int64_t>(missed));
        j.key("width").integer(w).key("height").integer(h);
        j.key("contactSheet").string((fs::path(r->dir) / "contact.png").string());
        j.key("audio").boolean(audio.present);
        j.key("audioClean").boolean(audio.quality.clean);
        j.key("audioOnsets").integer(static_cast<int64_t>(audio.onsets.size()));
        if (audio.present) j.key("wav").string((fs::path(r->dir) / "audio.wav").string());
        j.endObject();
        r->call->ok(j.take());
    }
}

#ifdef __linux__
void finish(Engine& e, std::shared_ptr<Recording> r) {
    auto* kms = e.vulkanPresenter() ? e.vulkanPresenter()->kmsDirectPresenter() : nullptr;
    if (kms) kms->setFrameTap(nullptr);
    r->capture.reset();
    ControlRecorder::activeSlot(e).reset();
    stopAudioCapture(e, *r);
    const double from = r->startMs, to = util::currentTimeMs();
    FrameTrace& tr = e.frameTrace();
    std::thread(writeRecording, r, tr.refreshPeriodMs(), tr.summaryJson(from, to), tr.summaryText(from, to),
                tr.toJson(from, to))
        .detach();
}
#endif

// The refresh period a windowed recording measures gaps against: the frame
// trace's when the window system reported one, else the rate of the display
// the window is on, else the median interval between the recorded presents.
double windowedRefreshMs(Engine& e, const Recording& r, double traced) {
    if (traced > 0.0) return traced;
    if (platform::Window* w = e.window())
        for (const platform::DisplayInfo& d : w->getDisplays())
            if (d.isCurrent && d.refreshRate > 1.0f) return 1000.0 / d.refreshRate;
    std::vector<double> d;
    for (size_t i = 1; i < r.frames.size(); ++i) d.push_back(r.frames[i].vblankMs - r.frames[i - 1].vblankMs);
    if (d.empty()) return 1000.0 / 60.0;
    std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end());
    return std::max(1.0, d[d.size() / 2]);
}

// Windowed or headless pipeline: each present the presenter read back, scaled
// into the recording's size (BGRA, as the scanout tap delivers it).
void recordWindowed(ControlServer& s, Engine& e, const ControlCallPtr& call, double secs, std::string dir,
                    double scale) {
    render::VulkanPresenter* presenter = e.vulkanPresenter();
    if (!presenter)
        return call->fail("record needs a Vulkan presenter (windowed, headless pipeline, or --drm)");
    // Read back every present for the recording's length only.
    const bool captureWas = presenter->capturePresents();
    presenter->setCapturePresents(true);
    e.presentNextFrame();
    auto r = std::make_shared<Recording>();
    r->dir = std::move(dir);
    r->durationMs = secs * 1000.0;
    r->scale = scale;
    r->call = call;
    const uint32_t fw = static_cast<uint32_t>(std::max(1, e.framePixelWidth()));
    const uint32_t fh = static_cast<uint32_t>(std::max(1, e.framePixelHeight()));
    r->width = std::max(16u, static_cast<uint32_t>(std::lround(fw * scale)) & ~1u);
    r->height = std::max(16u, static_cast<uint32_t>(std::lround(fh * scale)) & ~1u);
    const size_t frameBytes = static_cast<size_t>(r->width) * r->height * 4;
    double rawMb = call->number("max-mb", 3072);
    if (!std::isfinite(rawMb)) rawMb = 3072.0;
    const size_t capBytes = static_cast<size_t>(std::clamp(rawMb, 1.0, 4096.0)) << 20;
    r->maxFrames = std::max<size_t>(1, capBytes / frameBytes);
    // What was on screen before the recording is not part of it.
    r->lastSerial = presenter->readbackSerial();
    r->startMs = util::currentTimeMs();
    r->steppedEpochWallMs = r->startMs;
    startAudioCapture(e, *r, secs);
    ControlRecorder::activeSlot(e) = r;
    s.addTicker([&e, r, captureWas, secs]() {
        startAudioCapture(e, *r, secs);
        render::VulkanPresenter* p = e.vulkanPresenter();
        const uint64_t serial = p ? p->readbackSerial() : 0;
        if (p && serial != 0 && serial != r->lastSerial && r->frames.size() < r->maxFrames) {
            r->lastSerial = serial;
            std::vector<uint8_t> rgba;
            uint32_t w = 0, h = 0;
            if (p->readbackPixels(rgba, w, h) && w && h) {
                CapturedFrame f;
                f.rgba.resize(static_cast<size_t>(r->width) * r->height * 4);
                const SkPixmap src(SkImageInfo::Make(static_cast<int>(w), static_cast<int>(h), kRGBA_8888_SkColorType,
                                                     kUnpremul_SkAlphaType),
                                   rgba.data(), static_cast<size_t>(w) * 4);
                const SkPixmap dst(SkImageInfo::Make(static_cast<int>(r->width), static_cast<int>(r->height),
                                                     kBGRA_8888_SkColorType, kUnpremul_SkAlphaType),
                                   f.rgba.data(), static_cast<size_t>(r->width) * 4);
                if (src.scalePixels(dst, SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kNone))) {
                    const double presMs = e.frameTrace().lastPresentationMs();
                    f.vblankMs = (presMs > r->lastVblankMs && presMs >= r->startMs - 50.0)
                                     ? presMs
                                     : util::currentTimeMs();
                    r->lastVblankMs = f.vblankMs;
                    f.frame = e.frameNumber();
                    r->frames.push_back(std::move(f));
                }
            }
        } else if (r->frames.size() >= r->maxFrames) {
            r->overflow = true;
        }
        if (util::currentTimeMs() - r->startMs < r->durationMs && !r->overflow) return false;
        ControlRecorder::activeSlot(e).reset();
        if (p) p->setCapturePresents(captureWas);
        stopAudioCapture(e, *r);
        const double from = r->startMs, to = util::currentTimeMs();
        FrameTrace& tr = e.frameTrace();
        std::thread(writeRecording, r, windowedRefreshMs(e, *r, tr.refreshPeriodMs()), tr.summaryJson(from, to),
                    tr.summaryText(from, to), tr.toJson(from, to))
            .detach();
        return true;
    });
}

void cmdRecord(ControlServer& s, const ControlCallPtr& call) {
    Engine& e = s.engine();
    if (ControlRecorder::activeSlot(e)) return call->fail("a recording is already running");
    const double secs = std::clamp(std::atof(call->arg(0, "3").c_str()), 0.1, 60.0);
    std::string dir = call->arg(1);
    if (dir.empty()) dir = controlRuntimePath("record");
    const double scale = std::clamp(call->number("scale", 0.5), 0.1, 1.0);
    if (e.displayMode() != DisplayMode::Drm) return recordWindowed(s, e, call, secs, std::move(dir), scale);
#ifdef __linux__
    auto* kms = e.vulkanPresenter() ? e.vulkanPresenter()->kmsDirectPresenter() : nullptr;
    if (!kms || !e.vulkanContext()) return call->fail("record needs bro --drm (it records the scanout)");

    auto r = std::make_shared<Recording>();
    r->dir = dir;
    r->durationMs = secs * 1000.0;
    r->scale = scale;
    r->call = call;
    const uint32_t fw = static_cast<uint32_t>(e.framePixelWidth()), fh = static_cast<uint32_t>(e.framePixelHeight());
    r->width = std::max(16u, static_cast<uint32_t>(std::lround(fw * scale)) & ~1u);
    r->height = std::max(16u, static_cast<uint32_t>(std::lround(fh * scale)) & ~1u);
    const size_t frameBytes = static_cast<size_t>(r->width) * r->height * 4;
    double rawMb = call->number("max-mb", 3072);
    if (!std::isfinite(rawMb)) rawMb = 3072.0;
    const size_t capBytes = static_cast<size_t>(std::clamp(rawMb, 1.0, 4096.0)) << 20;
    r->maxFrames = std::max<size_t>(1, capBytes / frameBytes);
    r->frames.reserve(std::min<size_t>(r->maxFrames, static_cast<size_t>(secs * 250)));

    std::weak_ptr<Recording> weak = r;
    Engine* ep = &e;
    r->capture = std::make_unique<render::ScanoutCapture>(
        *e.vulkanContext(), r->width, r->height,
        [weak, ep](const uint8_t* bgra, uint32_t w, uint32_t h, const render::KmsDirectPresenter::FlipInfo& flip) {
            auto rec = weak.lock();
            if (!rec) return;
            if (rec->frames.size() >= rec->maxFrames) {
                rec->overflow = true;
                return;
            }
            // A plain copy here, on the frame's thread; the swizzle to RGBA
            // happens when the files are written.
            CapturedFrame f;
            f.rgba.assign(bgra, bgra + static_cast<size_t>(w) * h * 4);
            f.vblankMs = flip.vblankMs;
            f.seq = flip.sequence;
            f.frame = ep->frameNumber();
            rec->frames.push_back(std::move(f));
        });
    if (!r->capture->valid()) return call->fail("could not allocate the capture image/buffer");
    r->startMs = util::currentTimeMs();
    r->steppedEpochWallMs = r->startMs;
    startAudioCapture(e, *r, secs);
    kms->setFrameTap(r->capture.get());
    ControlRecorder::activeSlot(e) = r;
    s.addTicker([&e, r, secs]() {
        startAudioCapture(e, *r, secs);
        if (util::currentTimeMs() - r->startMs < r->durationMs && !r->overflow) return false;
        finish(e, r);
        return true;
    });
#else
    call->fail("record under DRM needs a build with DMA-BUF / DRM support");
#endif
}

}  // namespace

void registerControlRecordCommands(ControlServer& s) {
    s.registerCommand("record",
                      "[seconds=3] [dir] [--scale=0.5] [--max-mb=3072]  every presented frame + ear-aligned stereo "
                      "audio for a while: frames/, audio.wav, contact.png (with waveform strips), timeline.json, "
                      "summary.txt, frames.ffconcat",
                      [&s](const ControlCallPtr& c) { cmdRecord(s, c); });
}

void clearActiveControlRecording(Engine& e) {
    ControlRecorder::activeSlot(e).reset();
    ControlRecorder::inlineSlot(e).reset();
}

bool beginInlineAvRecording(Engine& e, const std::string& dir, double scale, bool steppedHeadless) {
    if (dir.empty() || ControlRecorder::inlineSlot(e)) return false;
    render::VulkanPresenter* presenter = e.vulkanPresenter();
    if (!presenter) return false;

    auto r = std::make_shared<Recording>();
    r->dir = dir;
    r->scale = std::clamp(scale, 0.1, 1.0);
    r->steppedHeadless = steppedHeadless;
    const uint32_t fw = static_cast<uint32_t>(std::max(1, e.framePixelWidth()));
    const uint32_t fh = static_cast<uint32_t>(std::max(1, e.framePixelHeight()));
    r->width = std::max(16u, static_cast<uint32_t>(std::lround(fw * r->scale)) & ~1u);
    r->height = std::max(16u, static_cast<uint32_t>(std::lround(fh * r->scale)) & ~1u);
    const size_t frameBytes = static_cast<size_t>(r->width) * r->height * 4;
    r->maxFrames = std::max<size_t>(1, (size_t(512) << 20) / frameBytes);
    r->lastSerial = presenter->readbackSerial();
    r->startMs = steppedHeadless ? e.clock().virtualNow() : util::currentTimeMs();
    r->steppedEpochWallMs = r->startMs;
    startAudioCapture(e, *r, 60.0);
    ControlRecorder::inlineSlot(e) = r;
    return true;
}

void captureInlineAvFrame(Engine& e, double vblankMs) {
    auto r = ControlRecorder::inlineRec(e);
    if (!r) return;
    startAudioCapture(e, *r, 60.0);
    render::VulkanPresenter* p = e.vulkanPresenter();
    if (!p || r->frames.size() >= r->maxFrames) {
        if (r->frames.size() >= r->maxFrames) r->overflow = true;
        return;
    }
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    if (!p->readbackPixels(rgba, w, h) || !w || !h) return;
    CapturedFrame f;
    f.rgba.resize(static_cast<size_t>(r->width) * r->height * 4);
    const SkPixmap src(SkImageInfo::Make(static_cast<int>(w), static_cast<int>(h), kRGBA_8888_SkColorType,
                                         kUnpremul_SkAlphaType),
                       rgba.data(), static_cast<size_t>(w) * 4);
    const SkPixmap dst(SkImageInfo::Make(static_cast<int>(r->width), static_cast<int>(r->height),
                                         kBGRA_8888_SkColorType, kUnpremul_SkAlphaType),
                       f.rgba.data(), static_cast<size_t>(r->width) * 4);
    if (!src.scalePixels(dst, SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kNone))) return;
    f.vblankMs = vblankMs;
    f.frame = e.frameNumber();
    r->frames.push_back(std::move(f));
}

bool finishInlineAvRecording(Engine& e, double refreshMs) {
    auto r = ControlRecorder::inlineRec(e);
    ControlRecorder::inlineSlot(e).reset();
    if (!r) return false;
    stopAudioCapture(e, *r);
    const double from = r->startMs, to = r->steppedHeadless ? e.clock().virtualNow() : util::currentTimeMs();
    FrameTrace& tr = e.frameTrace();
    writeRecording(r, refreshMs > 0.5 ? refreshMs : windowedRefreshMs(e, *r, tr.refreshPeriodMs()),
                   tr.summaryJson(from, to), tr.summaryText(from, to), tr.toJson(from, to));
    return true;
}

}  // namespace bro::engine
