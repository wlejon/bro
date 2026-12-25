#include "render/commands_on_canvas.h"

#include "gfx/canvas.h"
#include "render/canvas_renderer.h"
#include "render/command_buffer.h"
#include "render/command_replayer.h"

namespace bro::render {

namespace {

// Draws on a canvas of someone else's, whose saves it keeps to.
class GuestRenderer final : public CanvasRenderer {
public:
    GuestRenderer(gfx::Canvas& canvas, const FontFaces& faces) {
        canvas_ = &canvas;
        minSaveCount_ = canvas.saveCount();
        setFontFaces(faces);
    }
    void beginFrame(int, int) override {}
    void endFrame() override {}
};

} // namespace

void drawCommands(gfx::Canvas& canvas, const CommandBuffer& commands, const FontFaces& faces) {
    const int count = canvas.save();
    {
        GuestRenderer renderer(canvas, faces);
        CommandReplayer(&renderer).replay(commands);
    }
    canvas.restoreToCount(count);
}

} // namespace bro::render
