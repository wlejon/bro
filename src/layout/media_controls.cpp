#include "layout/media_controls.h"

#include "layout/el_video.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace bro::layout {

using bromath::Color;
using render::FontRef;
using render::LineMetrics;
using render::PointF;
using render::Renderer;

namespace {

constexpr float kBar = 40.0f, kButton = 36.0f, kEdge = 4.0f, kRow = 28.0f, kMenu = 200.0f;
constexpr float kThumb = 6.0f;
constexpr Color kNone{0, 0, 0, 0};
constexpr Color kInk{1, 1, 1, 1};
constexpr Color kGround{0.02f, 0.02f, 0.025f, 0.85f};
constexpr Color kTrack{1, 1, 1, 0.3f};
constexpr Color kOver{1, 1, 1, 0.15f};

/// A stream without an end has nothing to slide along.
bool ends(double duration) { return std::isfinite(duration) && duration > 0; }

std::string timeText(double seconds, bool hours) {
    const auto s = static_cast<long long>(std::isfinite(seconds) ? std::max(0.0, seconds) : 0.0);
    char text[48];
    if (hours) std::snprintf(text, sizeof text, "%lld:%02lld:%02lld", s / 3600, s / 60 % 60, s % 60);
    else std::snprintf(text, sizeof text, "%lld:%02lld", s / 60, s % 60);
    return text;
}

FontRef font(float size, int weight = 400) {
    FontRef f;
    f.family = "sans-serif";
    f.size = size;
    f.weight = weight;
    return f;
}

void drawSlider(Renderer& r, float x, float middle, float width, double at) {
    const float to = width * static_cast<float>(std::clamp(at, 0.0, 1.0));
    r.fillRoundRect(x, middle - 2, width, 4, 2, 2, kTrack);
    if (to > 0) r.fillRoundRect(x, middle - 2, to, 4, 2, 2, kInk);
    r.drawCircle(x + to, middle, kThumb, kInk, kNone, 0);
}

void drawPlay(Renderer& r, float cx, float cy, bool playing) {
    if (playing) {
        r.fillRect(cx - 6, cy - 7, 4, 14, kInk);
        r.fillRect(cx + 2, cy - 7, 4, 14, kInk);
        return;
    }
    const std::array<PointF, 3> triangle{{{cx - 5, cy - 8}, {cx + 8, cy}, {cx - 5, cy + 8}}};
    r.drawPolygon(triangle, kInk, kNone, 0);
}

void drawSpeaker(Renderer& r, float cx, float cy, bool muted, double volume) {
    const std::array<PointF, 6> speaker{
        {{cx - 9, cy - 3}, {cx - 5, cy - 3}, {cx, cy - 8}, {cx, cy + 8}, {cx - 5, cy + 3}, {cx - 9, cy + 3}}};
    r.drawPolygon(speaker, kInk, kNone, 0);
    if (muted || volume <= 0) {
        r.drawLine(cx + 3, cy - 4, cx + 10, cy + 4, kInk, 2);
        r.drawLine(cx + 10, cy - 4, cx + 3, cy + 4, kInk, 2);
        return;
    }
    r.save();
    r.translate(cx, cy);
    r.drawPath("M3 -4 A5 5 0 0 1 3 4", kNone, kInk, 2);
    if (volume > 0.5) r.drawPath("M5.5 -7.5 A9 9 0 0 1 5.5 7.5", kNone, kInk, 2);
    r.restore();
}

void drawFullscreen(Renderer& r, float cx, float cy) {
    for (const float sx : {-1.0f, 1.0f})
        for (const float sy : {-1.0f, 1.0f}) {
            r.drawLine(cx + sx * 8, cy + sy * 7, cx + sx * 3, cy + sy * 7, kInk, 2);
            r.drawLine(cx + sx * 8, cy + sy * 7, cx + sx * 8, cy + sy * 2, kInk, 2);
        }
}

}  // namespace

float MediaControls::covers(float height) const { return !shown ? 0 : sound ? height : std::min(kBar, height); }

MediaControls::Places MediaControls::places(float width, float height, double duration) const {
    Places p;
    const float tall = covers(height);
    if (tall <= 0 || width <= 0) return p;
    p.bar = {0, height - tall, width, tall};
    const auto button = [&](float x) { return Rect{x, p.bar.y, kButton, tall}; };
    float left = kEdge, right = width - kEdge;
    p.play = button(left);
    left += kButton;
    const auto fromRight = [&](Rect& to, float w) {
        if (right - w < left) return;
        right -= w;
        to = {right, p.bar.y, w, tall};
    };
    if (!sound) fromRight(p.full, kButton);
    if (!sound && !rows.empty()) fromRight(p.captions, kButton);
    if (width >= 360) fromRight(p.volume, 72);
    fromRight(p.mute, kButton);
    const float wide = duration >= 3600 && ends(duration) ? 118.0f : 84.0f;
    if (width >= 240 && left + wide <= right) {
        p.time = {left, p.bar.y, wide, tall};
        left += wide;
    }
    if (ends(duration) && right - left >= 40) p.seek = {left, p.bar.y, right - left, tall};
    if (p.captions.w > 0) {
        p.visible = std::clamp(static_cast<int>((p.bar.y - 2 * kEdge) / kRow), 0, static_cast<int>(rows.size()));
        if (open && p.visible > 0) {
            const float w = std::min(kMenu, width - 2 * kEdge), h = static_cast<float>(p.visible) * kRow;
            p.menu = {std::max(kEdge, p.captions.x + p.captions.w - w), p.bar.y - kEdge - h, w, h};
        }
    }
    return p;
}

MediaControls::Hit MediaControls::at(float x, float y, float width, float height, double duration) const {
    const Places p = places(width, height, duration);
    const auto along = [&](const Rect& r) {
        const float room = r.w - 4 * kThumb;
        return room > 0 ? std::clamp(static_cast<double>((x - r.x - 2 * kThumb) / room), 0.0, 1.0) : 0.0;
    };
    if (p.menu.has(x, y)) {
        const int row = first + static_cast<int>((y - p.menu.y) / kRow);
        if (row >= 0 && row < static_cast<int>(rows.size())) return {Part::Row, static_cast<double>(row)};
        return {Part::Menu, 0};
    }
    if (p.play.has(x, y)) return {Part::Play, 0};
    if (p.seek.has(x, y)) return {Part::Seek, along(p.seek)};
    if (p.mute.has(x, y)) return {Part::Mute, 0};
    if (p.volume.has(x, y)) return {Part::Volume, along(p.volume)};
    if (p.captions.has(x, y)) return {Part::Captions, static_cast<double>(p.visible)};
    if (p.full.has(x, y)) return {Part::Fullscreen, 0};
    if (p.bar.has(x, y)) return {Part::Bar, 0};
    return {};
}

void MediaControls::draw(Renderer& r, const ElVideo& video, float x, float y, float width, float height) const {
    const double duration = video.duration();
    const Places p = places(width, height, duration);
    if (p.bar.w <= 0) return;
    r.save();
    r.setClip(x, y, width, height);
    r.translate(x, y);
    r.fillRect(p.bar.x, p.bar.y, p.bar.w, p.bar.h, kGround);

    const float middle = p.bar.y + p.bar.h / 2;
    const auto ground = [&](const Rect& b, Part part) {
        if (over == part && b.w > 0) r.fillRoundRect(b.x + 2, middle - 16, b.w - 4, 32, 4, 4, kOver);
    };
    ground(p.play, Part::Play);
    drawPlay(r, p.play.x + p.play.w / 2, middle, video.isPlaying());

    if (p.time.w > 0) {
        const bool hours = ends(duration) && duration >= 3600;
        std::string text = timeText(video.currentTime(), hours);
        if (ends(duration)) text += " / " + timeText(duration, hours);
        const LineMetrics lm = LineMetrics::from(r.measureText("0", font(12)));
        r.drawText(text, p.time.x + 4, lm.baselineY(p.bar.y, p.bar.h), font(12), kInk);
    }
    const auto slider = [&](const Rect& s, double at) {
        if (s.w > 0) drawSlider(r, s.x + 2 * kThumb, middle, s.w - 4 * kThumb, at);
    };
    slider(p.seek, ends(duration) ? video.currentTime() / duration : 0.0);
    slider(p.volume, video.muted() ? 0.0 : video.volume());
    if (p.mute.w > 0) {
        ground(p.mute, Part::Mute);
        drawSpeaker(r, p.mute.x + p.mute.w / 2, middle, video.muted(), video.volume());
    }
    if (p.captions.w > 0) {
        ground(p.captions, Part::Captions);
        const float cx = p.captions.x + p.captions.w / 2;
        // The first row is "Off".
        const bool on = !rows[0].on;
        r.drawRoundRectRadii(cx - 11, middle - 8, 22, 16, {{3, 3, 3, 3}, {3, 3, 3, 3}}, 1.5f, kInk);
        const FontRef f = font(9, 700);
        const float w = r.measureText("CC", f).width;
        r.drawText("CC", cx - w / 2, LineMetrics::from(r.measureText("C", f)).baselineY(middle - 8, 16), f, kInk);
        if (on) r.fillRect(cx - 11, middle + 11, 22, 2, kInk);
    }
    if (p.full.w > 0) {
        ground(p.full, Part::Fullscreen);
        drawFullscreen(r, p.full.x + p.full.w / 2, middle);
    }

    if (p.menu.w > 0) {
        r.fillRoundRect(p.menu.x, p.menu.y, p.menu.w, p.menu.h, 4, 4, kGround);
        r.setClip(p.menu.x, p.menu.y, p.menu.w, p.menu.h);
        const FontRef f = font(13);
        const LineMetrics lm = LineMetrics::from(r.measureText("x", f));
        for (int i = 0; i < p.visible; ++i) {
            const int at = first + i;
            if (at < 0 || at >= static_cast<int>(rows.size())) continue;
            const Row& row = rows[static_cast<size_t>(at)];
            const float top = p.menu.y + static_cast<float>(i) * kRow;
            if (over == Part::Row && overRow == at) r.fillRect(p.menu.x, top, p.menu.w, kRow, kOver);
            if (row.on) {
                const float my = top + kRow / 2;
                r.drawLine(p.menu.x + 9, my, p.menu.x + 13, my + 4, kInk, 2);
                r.drawLine(p.menu.x + 13, my + 4, p.menu.x + 20, my - 5, kInk, 2);
            }
            r.drawText(row.label, p.menu.x + 28, lm.baselineY(top, kRow), f, kInk);
        }
    }
    r.restore();
}

}  // namespace bro::layout
