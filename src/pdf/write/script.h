#pragma once

// A document's drawing, kept: gone through once, however many pages it is cut
// into, and on each of them only what lies there is drawn.

#include "pdf/write/painter.h"
#include "pdf/write/surface.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace bro::pdf::write {

class Script final : public Surface {
public:
    void save() override;
    void saveLayer(const gfx::Layer& layer) override;
    void restore() override;
    int saveCount() const override { return int(stack_.size()) + 1; }

    const gfx::Matrix& matrix() const override { return now_.matrix; }
    void setMatrix(const gfx::Matrix& m) override;

    void clipPath(const gfx::Path& p, bool outside = false) override;
    void clipRect(const gfx::Rect& r) override;
    void clipRRect(const gfx::RRect& r, bool outside = false) override;
    const gfx::Rect& clipBounds() const override { return now_.clip; }

    void drawPath(const gfx::Path& path, const gfx::Paint& paint) override;
    void drawRect(const gfx::Rect& r, const gfx::Paint& paint) override;
    void drawRRect(const gfx::RRect& r, const gfx::Paint& paint) override;
    void drawAround(const gfx::RRect& r, const gfx::Paint& paint) override;
    void drawImage(const gfx::ImageRef& image, const gfx::Rect& src, const gfx::Rect& dst, gfx::Sampling sampling,
                   const gfx::Paint& paint) override;
    void drawText(const render::TextBlob& blob, std::span<const GlyphText> texts, float x, float y, const gfx::Paint& paint,
                  bool selectable = true) override;
    void drawBackdrop(const gfx::Layer& layer, const gfx::RRect& box) override;

    /// What is drawn next, as Painter::setSubject has it.
    void setSubject(int subject) { subject_ = subject; }

    /// Whatever `draw` draws, within `box`.
    void put(const gfx::Rect& box, std::function<void(Painter&)> draw);
    /// What `draw` draws here, unless on a page `taken` says that it has seen
    /// to it, within `box`.
    void unless(const gfx::Rect& box, std::function<bool(Painter&)> taken, const std::function<void()>& draw);
    /// Between the two: on every page, from where that begins and not from
    /// where the document does.
    void beginPage();
    void endPage();

    /// Nothing is added after.
    void finish();

    /// Draws what `p` shows of it, in the coordinates `p` has now and `y`
    /// further down. `decoration`: whatever its subjects.
    void play(Painter& p, float y, bool decoration) const;

private:
    enum class Kind : uint8_t { Draw, Set, Group, Unless, Page };
    struct Op {
        Kind kind = Kind::Draw;
        bool always = false;       // what is around it is not the same without it
        bool whole = false;        // a filter: all that is in it counts
        int subject = 0;
        float top = 0, bottom = 0; // how far it reaches
        size_t end = 0;            // of a group and the like: what comes after it
        std::function<void(Painter&, const gfx::Matrix& base)> run;
        std::function<bool(Painter&)> taken;
    };
    struct State {
        gfx::Matrix matrix;
        gfx::Rect clip{-1e30f, -1e30f, 1e30f, 1e30f};
        size_t group = 0;          // the op that saved the state below
        float top = 1e30f, bottom = -1e30f;   // of what is drawn since
    };
    struct View {
        gfx::Matrix base, page;
        float top = 0, bottom = 0;
        bool decoration = false;
    };

    void set(std::function<void(Painter&, const gfx::Matrix&)> run);
    /// Something within `box`, in the coordinates there are now.
    void draw(const gfx::Rect& box, std::function<void(Painter&, const gfx::Matrix&)> run);
    void reach(float top, float bottom);
    void open(Op op);
    void close();
    void range(Painter& p, size_t from, size_t to, const View& view) const;

    std::vector<Op> ops_;
    State now_;
    std::vector<State> stack_;
    int subject_ = 0;
};

} // namespace bro::pdf::write
