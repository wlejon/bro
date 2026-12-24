#include "render/software_cursor.h"

#include "gfx/canvas.h"

namespace bro::render {

namespace {

constexpr gfx::Color kWhite{1, 1, 1, 1};
constexpr gfx::Color kBlack{0, 0, 0, 1};

gfx::Paint line(gfx::Color color, float width, bool round = false) {
    gfx::Paint p;
    p.color = color;
    gfx::Stroke& s = p.stroke.emplace();
    s.width = width;
    if (round) {
        s.cap = gfx::Stroke::Cap::Round;
        s.join = gfx::Stroke::Join::Round;
    }
    return p;
}

// White with a black edge and a soft shadow.
void drawVectorCursor(gfx::Canvas& canvas, float x, float y, float scale, float hotX, float hotY, const gfx::Path& shape) {
    canvas.save();
    canvas.translate(x - hotX * scale, y - hotY * scale);
    canvas.scale(scale, scale);

    gfx::Paint shadow;
    shadow.color = gfx::Color::rgba8(0, 0, 0, 80);
    shadow.blur = 1.5f;
    canvas.save();
    canvas.translate(1.0f, 1.5f);
    canvas.drawPath(shape, shadow);
    canvas.restore();

    gfx::Paint fill;
    fill.color = kWhite;
    canvas.drawPath(shape, fill);
    canvas.drawPath(shape, line(kBlack, 1.25f, true));
    canvas.restore();
}

void drawArrow(gfx::Canvas& canvas, float x, float y, float scale) {
    gfx::Path b;
    b.moveTo({0.0f, 0.0f});
    b.lineTo({0.0f, 17.0f});
    b.lineTo({4.2f, 13.0f});
    b.lineTo({7.5f, 20.0f});
    b.lineTo({10.0f, 18.8f});
    b.lineTo({6.8f, 12.0f});
    b.lineTo({12.0f, 12.0f});
    b.close();

    drawVectorCursor(canvas, x, y, scale, 0.0f, 0.0f, b);
}

void drawPointer(gfx::Canvas& canvas, float x, float y, float scale) {
    gfx::Path b;
    b.moveTo({4.5f, 1.0f});
    b.lineTo({7.0f, 1.0f});
    b.lineTo({7.0f, 9.0f});
    b.lineTo({9.5f, 9.0f});
    b.lineTo({9.5f, 11.0f});
    b.lineTo({12.0f, 11.0f});
    b.lineTo({12.0f, 13.5f});
    b.lineTo({14.0f, 13.5f});
    b.lineTo({14.0f, 18.0f});
    b.lineTo({11.5f, 21.5f});
    b.lineTo({4.5f, 21.5f});
    b.lineTo({1.5f, 17.0f});
    b.lineTo({2.8f, 12.0f});
    b.lineTo({4.5f, 13.5f});
    b.close();

    drawVectorCursor(canvas, x, y, scale, 4.5f, 1.0f, b);
}

void drawIBeam(gfx::Canvas& canvas, float x, float y, float scale) {
    gfx::Path b;
    // Top bar
    b.moveTo({1.0f, 1.0f});
    b.lineTo({7.0f, 1.0f});
    // Vertical stem
    b.moveTo({4.0f, 1.0f});
    b.lineTo({4.0f, 17.0f});
    // Bottom bar
    b.moveTo({1.0f, 17.0f});
    b.lineTo({7.0f, 17.0f});

    // Draw dark outer stroke, then white inner stroke for high contrast
    canvas.save();
    canvas.translate(x - 4.0f * scale, y - 9.0f * scale);
    canvas.scale(scale, scale);

    canvas.drawPath(b, line(kBlack, 3.0f, true));

    canvas.drawPath(b, line(kWhite, 1.2f, true));

    canvas.restore();
}

void drawCrosshair(gfx::Canvas& canvas, float x, float y, float scale) {
    canvas.save();
    canvas.translate(x, y);
    canvas.scale(scale, scale);

    gfx::Path b;
    // Center circle
    b.addOval({-4.5f, -4.5f, 4.5f, 4.5f});
    // 4 ticks
    b.moveTo({0.0f, -8.0f}); b.lineTo({0.0f, -4.5f});
    b.moveTo({0.0f, 4.5f});  b.lineTo({0.0f, 8.0f});
    b.moveTo({-8.0f, 0.0f}); b.lineTo({-4.5f, 0.0f});
    b.moveTo({4.5f, 0.0f});  b.lineTo({8.0f, 0.0f});

    const gfx::Paint bg = line(kBlack, 3.0f);
    canvas.drawPath(b, bg);

    const gfx::Paint fg = line(kWhite, 1.2f);
    canvas.drawPath(b, fg);

    canvas.restore();
}

void drawMove(gfx::Canvas& canvas, float x, float y, float scale) {
    gfx::Path b;
    // North arrow
    b.moveTo({9.0f, 1.0f}); b.lineTo({6.5f, 4.0f}); b.lineTo({8.0f, 4.0f});
    b.lineTo({8.0f, 8.0f});
    // West arrow
    b.lineTo({4.0f, 8.0f}); b.lineTo({4.0f, 6.5f}); b.lineTo({1.0f, 9.0f});
    b.lineTo({4.0f, 11.5f}); b.lineTo({4.0f, 10.0f}); b.lineTo({8.0f, 10.0f});
    // South arrow
    b.lineTo({8.0f, 14.0f}); b.lineTo({6.5f, 14.0f}); b.lineTo({9.0f, 17.0f});
    b.lineTo({11.5f, 14.0f}); b.lineTo({10.0f, 14.0f}); b.lineTo({10.0f, 10.0f});
    // East arrow
    b.lineTo({14.0f, 10.0f}); b.lineTo({14.0f, 11.5f}); b.lineTo({17.0f, 9.0f});
    b.lineTo({14.0f, 6.5f}); b.lineTo({14.0f, 8.0f}); b.lineTo({10.0f, 8.0f});
    b.lineTo({10.0f, 4.0f}); b.lineTo({11.5f, 4.0f});
    b.close();

    drawVectorCursor(canvas, x, y, scale, 9.0f, 9.0f, b);
}

void drawResizeEW(gfx::Canvas& canvas, float x, float y, float scale) {
    gfx::Path b;
    b.moveTo({1.0f, 5.0f});
    b.lineTo({4.5f, 2.0f}); b.lineTo({4.5f, 4.0f});
    b.lineTo({13.5f, 4.0f}); b.lineTo({13.5f, 2.0f});
    b.lineTo({17.0f, 5.0f});
    b.lineTo({13.5f, 8.0f}); b.lineTo({13.5f, 6.0f});
    b.lineTo({4.5f, 6.0f}); b.lineTo({4.5f, 8.0f});
    b.close();

    drawVectorCursor(canvas, x, y, scale, 9.0f, 5.0f, b);
}

void drawResizeNS(gfx::Canvas& canvas, float x, float y, float scale) {
    gfx::Path b;
    b.moveTo({5.0f, 1.0f});
    b.lineTo({8.0f, 4.5f}); b.lineTo({6.0f, 4.5f});
    b.lineTo({6.0f, 13.5f}); b.lineTo({8.0f, 13.5f});
    b.lineTo({5.0f, 17.0f});
    b.lineTo({2.0f, 13.5f}); b.lineTo({4.0f, 13.5f});
    b.lineTo({4.0f, 4.5f}); b.lineTo({2.0f, 4.5f});
    b.close();

    drawVectorCursor(canvas, x, y, scale, 5.0f, 9.0f, b);
}

void drawNotAllowed(gfx::Canvas& canvas, float x, float y, float scale) {
    canvas.save();
    canvas.translate(x, y);
    canvas.scale(scale, scale);

    const gfx::Paint bg = line(kBlack, 3.0f);
    canvas.drawCircle({0.0f, 0.0f}, 7.0f, bg);
    canvas.drawLine({-4.9f, -4.9f}, {4.9f, 4.9f}, bg);

    const gfx::Paint fg = line(gfx::Color::rgba8(220, 40, 40), 1.8f);
    canvas.drawCircle({0.0f, 0.0f}, 7.0f, fg);
    canvas.drawLine({-4.9f, -4.9f}, {4.9f, 4.9f}, fg);

    canvas.restore();
}

} // namespace

void drawSoftwareCursor(gfx::Canvas& canvas, float x, float y, const std::string& shape, float scale) {
    if (shape == "none" || shape.empty()) return;

    if (scale <= 0.0f) scale = 1.0f;

    if (shape == "pointer" || shape == "hand") {
        drawPointer(canvas, x, y, scale);
    } else if (shape == "text" || shape == "vertical-text" || shape == "xterm") {
        drawIBeam(canvas, x, y, scale);
    } else if (shape == "crosshair" || shape == "cell") {
        drawCrosshair(canvas, x, y, scale);
    } else if (shape == "move") {
        drawMove(canvas, x, y, scale);
    } else if (shape == "ew-resize" || shape == "col-resize") {
        drawResizeEW(canvas, x, y, scale);
    } else if (shape == "ns-resize" || shape == "row-resize") {
        drawResizeNS(canvas, x, y, scale);
    } else if (shape == "not-allowed" || shape == "no-drop") {
        drawNotAllowed(canvas, x, y, scale);
    } else {
        // "default", "auto", "wait", "progress", etc.
        drawArrow(canvas, x, y, scale);
    }
}

} // namespace bro::render
