#include "pdf/write/print.h"

#include "canvas/canvas_scene.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/paged_content.h"
#include "layout/draw_traversal.h"
#include "layout/el_input.h"
#include "layout/el_select.h"
#include "layout/el_textarea.h"
#include "layout/element_ref_adapter.h"
#include "layout/image_loading.h"
#include "layout/shaped_text_metrics.h"
#include "pdf/write/archive.h"
#include "pdf/write/canvas_vectors.h"
#include "pdf/write/fields.h"
#include "pdf/write/labels.h"
#include "pdf/write/leaders.h"
#include "pdf/write/margin_boxes.h"
#include "pdf/write/marks.h"
#include "pdf/write/page_content.h"
#include "pdf/write/paginate.h"
#include "pdf/write/painter.h"
#include "pdf/write/pdf_renderer.h"
#include "pdf/write/picture_files.h"
#include "pdf/write/script.h"
#include "pdf/write/tags.h"
#include "render/paint_helpers.h"
#include "render/layer_source.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace bro::pdf::write {

namespace {

std::string_view styleOf(const dom::Element* el, std::string_view name) {
    const auto& s = el->computedStyle();
    const auto it = s.find(name);
    return it == s.end() ? std::string_view() : std::string_view(it->second);
}

// ---- The screen's state, put back when the printing is over ------------------------

class AsPrinted {
public:
    /// `paged` is filled in between layouts, each time with a refill().
    AsPrinted(dom::Document& doc, const PrintHost& host, dom::PagedContent& paged)
        : doc_(doc), host_(host), paged_(paged), media_(doc.mediaContext()), scrollX_(doc.viewportScrollX()), scrollY_(doc.viewportScrollY()),
          width_(doc.layoutViewportWidth()), height_(doc.layoutViewportHeight()), transitions_(doc.transitionManager()),
          time_(doc.animationTime()) {
        // Nothing eases from how the screen looks to how the paper does.
        doc.setTransitionManager(nullptr, time_);
        layout::ElementRefAdapter::setHoveredElement(nullptr);
        doc.setViewportScroll(0, 0);
        dom::Element* active = doc.activeElement();
        if (active) {
            input_ = active->inputControl();
            area_ = active->textareaControl();
        }
        if (input_ && !input_->isFocused()) input_ = nullptr;
        if (area_ && !area_->isFocused()) area_ = nullptr;
        if (input_) input_->setFocused(false);   // no caret
        if (area_) area_->setFocused(false);
        doc.setPagedContent(&paged_);
        doc.setMediaType("print");
        doc.setMediaColorScheme("light");
    }
    ~AsPrinted() {
        for (const Frame& f : frames_) f.document->performLayout(f.width, f.height, *host_.metrics);
        doc_.setPagedContent(nullptr);
        doc_.setMediaType(media_.mediaType);
        doc_.setMediaColorScheme(media_.colorScheme);
        doc_.setMediaViewport(media_.viewportWidth, media_.viewportHeight);
        doc_.setViewportScroll(scrollX_, scrollY_);
        if (input_) input_->setFocused(true);
        if (area_) area_->setFocused(true);
        layout::ElementRefAdapter::setHoveredElement(host_.hovered);
        doc_.resolveStyles();
        if (width_ > 0) doc_.performLayout(width_, height_, *host_.metrics);
        doc_.setTransitionManager(transitions_, time_);
        doc_.markDirty();
    }
    AsPrinted(const AsPrinted&) = delete;
    AsPrinted& operator=(const AsPrinted&) = delete;

    void layOut(float width, float height) {
        doc_.setMediaViewport(width, height);
        doc_.resolveStyles();
        doc_.performLayout(width, height, *host_.metrics);
    }

    /// What the generated content has of the pages has changed.
    void refill() { doc_.setPagedContent(&paged_); }

    // A frame's document at the size its element has on the page.
    void layOutFrame(dom::Document* frame, float width, float height) {
        const float w = frame->layoutViewportWidth(), h = frame->layoutViewportHeight();
        if (std::abs(w - width) < 0.5f && std::abs(h - height) < 0.5f) return;
        if (std::none_of(frames_.begin(), frames_.end(), [&](const Frame& f) { return f.document == frame; }))
            frames_.push_back(Frame{frame, w, h});
        frame->performLayout(width, height, *host_.metrics);
    }

private:
    struct Frame {
        dom::Document* document;
        float width, height;
    };
    dom::Document& doc_;
    const PrintHost& host_;
    dom::PagedContent& paged_;
    htmlayout::css::MediaContext media_;
    float scrollX_, scrollY_, width_, height_;
    dom::TransitionManager* transitions_;
    double time_;
    layout::ElInput* input_ = nullptr;
    layout::ElTextarea* area_ = nullptr;
    std::vector<Frame> frames_;
};

// ---- What layers of their own show ----------------------------------------------------

// Taken before the document is laid out for paper: a canvas sized by its box
// would start again at another size.
struct Art {
    std::optional<canvas::CanvasScene::Drawing> drawing;   // a 2D canvas, by its commands
    gfx::ImageRef flat;                                    // and as it looks
    gfx::ImageRef layer;                                   // WebGL, a scene, ...
};
using Arts = std::unordered_map<const dom::Element*, Art>;

void takeArt(dom::Element* root, const PrintHost& host, Arts& arts, int depth = 0) {
    walkElements(root, [&](dom::Element* el) {
        if (auto* scene = static_cast<canvas::CanvasScene*>(el->canvasScene())) {
            Art& art = arts[el];
            scene->flush();
            if (scene->format().plain()) {
                art.drawing = scene->drawing();
                art.flat = scene->snapshotImage();
            } else if (const int w = scene->width(), h = scene->height(); const uint8_t* px = scene->snapshotPixels(w, h)) {
                art.flat = gfx::Image::copy(px, w, h, size_t(w) * 4, false);   // a PDF's pictures are sRGB
            }
        }
        if ((el->sceneGraph() || el->webglContext() || el->kernelCanvas() || el->webgpuContext() ||
             el->controlKind() == dom::ControlKind::RemoteView) &&
            host.layerPicture)
            arts[el].layer = host.layerPicture(el);
        if (el->iframeDoc() && host.frameDocument && depth < 8)
            if (dom::Document* inner = host.frameDocument(el)) takeArt(inner->documentElement(), host, arts, depth + 1);
        return true;
    });
}

// ---- Drawing ------------------------------------------------------------------------------

struct Job {
    dom::Document& doc;
    dom::Element* root;          // what is printed
    bool whole;                  // all of the document
    const PrintHost& host;
    const Arts& arts;
    AsPrinted& state;
    Pool& pool;
    std::unordered_set<dom::Element*> fixed;   // on every page
    std::unordered_set<dom::Element*> apart;   // footnotes and running elements, drawn where their sheet has them
    std::unordered_set<dom::Element*> skipped; // both: not in the column
    float left = 0;             // of the document's px, at the content box's left
    float originX = 0, originY = 0;            // the content origin of what `root` is in
    Tags* tags = nullptr;
    bool again = false;         // what is drawn now is on another sheet too: decoration
    Fields* fields = nullptr;   // where controls become fields
    // The document as it is laid out now, drawn: by the size of the viewport,
    // and whether it is what is fixed or all the rest.
    std::map<std::tuple<int, int, bool>, std::unique_ptr<Script>> scripts;
};

void drawArt(Job& job, Painter& p, const layout::DrawTraversal::LayerBreak& lb, int depth);

void setUp(Job& job, layout::DrawTraversal& traversal, Painter& p, const dom::Document& doc, int depth) {
    traversal.setBasePath(doc.basePath());
    traversal.setLayerBreakCallback(
        [&job, &p, depth](const layout::DrawTraversal::LayerBreak& lb) { drawArt(job, p, lb, depth); });
    if (job.tags)
        traversal.setSubjectCallback([&job, &p](const dom::Node* node, std::string_view part) {
            p.setSubject(node && !job.again ? job.tags->subject(node, part) : 0);
        });
    if (job.fields)
        traversal.setControlCallback([&job, &p](dom::Element* el, float offsetX, float offsetY) {
            // What the structure leaves out as decoration is no field either.
            if (job.again || (job.tags && job.tags->subject(el, {}) == 0)) return false;
            return job.fields->take(el, p, offsetX, offsetY);
        });
}

void drawArt(Job& job, Painter& p, const layout::DrawTraversal::LayerBreak& lb, int depth) {
    const gfx::Rect box = gfx::Rect::xywh(lb.localX, lb.localY, lb.localW, lb.localH);
    if (box.empty() || !lb.element) return;
    if (std::holds_alternative<render::IframeLayerSource>(lb.source)) {
        dom::Document* inner = job.host.frameDocument && depth < 8 ? job.host.frameDocument(lb.element) : nullptr;
        if (!inner || !inner->documentElement()) return;
        job.state.layOutFrame(inner, box.width(), box.height());
        p.save();
        p.clipRect(box);
        p.concat(gfx::Matrix::translate(box.left, box.top));
        {
            PdfRenderer within(p, *job.host.renderer);
            layout::DrawTraversal traversal(&within);
            setUp(job, traversal, p, *inner, depth + 1);
            traversal.draw(inner->documentElement(), -inner->viewportScrollX(), -inner->viewportScrollY(),
                           int(std::ceil(box.width())), int(std::ceil(box.height())), 0);
        }
        p.restore();
        return;
    }
    const auto found = job.arts.find(lb.element);
    if (found == job.arts.end()) return;
    const Art& art = found->second;
    gfx::ImageRef image = art.layer;
    if (std::holds_alternative<render::CanvasLayerSource>(lb.source)) {
        if (art.drawing && drawCanvas(p, *art.drawing, box)) return;
        image = art.flat;
    }
    if (!image) return;
    const std::string_view rendering = styleOf(lb.element, "image-rendering");
    const bool hard = rendering == "pixelated" || rendering == "crisp-edges";
    p.drawImage(image, gfx::Rect::xywh(0, 0, float(image->width()), float(image->height())), box,
                gfx::Sampling{hard ? gfx::Sampling::Filter::Nearest : gfx::Sampling::Filter::Linear, false}, gfx::Paint{});
}

// Notes the boxes that are not in the column, outermost only. Of an element
// printed alone, those fixed are drawn with it.
void findApart(Job& job) {
    job.fixed.clear();
    job.apart.clear();
    walkElements(job.root, [&](dom::Element* el) {
        if (el == job.root) return true;
        const bool fixed = styleOf(el, "position") == "fixed";
        if (dom::establishesFixedContainingBlock(el) && !fixed) return false;
        if (!fixed) return true;
        if (!dom::pagedRole(el).empty()) job.apart.insert(el);
        else if (job.whole) job.fixed.insert(el);
        return false;
    });
    job.skipped = job.fixed;
    job.skipped.insert(job.apart.begin(), job.apart.end());
}

// One of `job.apart`, its margin box's corner at (x, y) of the sheet.
void drawApart(Job& job, Painter& p, const dom::Element* el, float x, float y, float scale) {
    const auto& margin = el->layoutBox().margin;
    p.save();
    p.concat(gfx::Matrix::translate(x, y) * gfx::Matrix::scale(scale, scale) * gfx::Matrix::translate(margin.left, margin.top));
    {
        PdfRenderer r(p, *job.host.renderer);
        layout::DrawTraversal traversal(&r);
        setUp(job, traversal, p, job.doc, 0);
        traversal.setViewport(int(std::ceil(job.doc.layoutViewportWidth())), 1 << 16);
        traversal.drawAlone(const_cast<dom::Element*>(el));
    }
    p.restore();
}

// All of the column, or with `fixed` what is on every page, in a viewport of
// this size: drawn the first time it is asked for.
const Script& scriptOf(Job& job, int across, int down, bool fixed) {
    std::unique_ptr<Script>& kept = job.scripts[{across, down, fixed}];
    if (kept) return *kept;
    kept = std::make_unique<Script>();
    Script& script = *kept;
    PdfRenderer r(script, *job.host.renderer);
    layout::DrawTraversal traversal(&r);
    traversal.setBasePath(job.doc.basePath());
    traversal.setViewportCallback([&script](bool begins) { begins ? script.beginPage() : script.endPage(); });
    traversal.setLayerBreakCallback([&job, &script](const layout::DrawTraversal::LayerBreak& lb) {
        script.put(gfx::Rect::xywh(lb.localX, lb.localY, lb.localW, lb.localH), [&job, lb](Painter& p) { drawArt(job, p, lb, 0); });
    });
    if (job.tags)
        traversal.setSubjectCallback([&job, &script](const dom::Node* node, std::string_view part) {
            script.setSubject(node ? job.tags->subject(node, part) : 0);
        });
    if (job.fields)
        traversal.setControlCallback([&job, &script, &r](dom::Element* el, float x, float y) {
            // What the structure leaves out as decoration is no field either.
            if (!Fields::suits(el) || (job.tags && job.tags->subject(el, {}) == 0)) return false;
            const auto& box = el->layoutBox();
            const float left = box.padding.left + box.border.left, top = box.padding.top + box.border.top;
            script.unless(gfx::Rect::xywh(box.contentRect.x + x - left, box.contentRect.y + y - top, box.fullWidth(), box.fullHeight()),
                          [&job, el, x, y](Painter& p) { return !job.again && job.fields->take(el, p, x, y); },
                          [&] {
                              const auto& style = el->computedStyle();
                              if (layout::ElInput* input = el->inputControl()) input->draw(&r, box, style, x, y);
                              else if (layout::ElTextarea* area = el->textareaControl()) area->draw(&r, box, style, x, y);
                              else if (layout::ElSelect* select = el->selectControl()) select->draw(&r, box, style, x, y);
                          });
            return true;
        });
    const std::unordered_set<dom::Element*>& apart = fixed ? job.fixed : job.skipped;
    if (!apart.empty()) {
        traversal.setPromotedElements(&apart);
        traversal.setPaintMode(fixed ? layout::DrawTraversal::PaintMode::PromotedOnly : layout::DrawTraversal::PaintMode::BaseSkipPromoted);
    }
    if (fixed) {
        traversal.draw(job.root, 0, 0, across, down, 0);
    } else if (job.whole) {
        traversal.draw(job.root, -job.left, 0, across, down, 0);
    } else {
        traversal.setViewport(across, down);
        traversal.drawSubtree(job.root, job.originX - job.left, job.originY);
    }
    script.finish();
    return script;
}

// A sheet's footnotes, under their line.
void drawNotes(Job& job, Painter& p, const Sheet& sheet) {
    const PageStyle& style = sheet.style;
    const NoteArea area = noteAreaOf(style);
    if (area.border > 0) {
        bromath::Color colour{0, 0, 0, 1};
        if (!area.colour.empty()) layout::DrawTraversal::tryParseColor(area.colour, colour);
        gfx::Paint paint;
        paint.color = render::toGfxColor(colour);
        p.drawRect(gfx::Rect::xywh(style.left, style.top + sheet.notesAt * sheet.scale + area.margin,
                                   style.contentWidth() * (area.across ? 1.0f : 1 / 3.0f), area.border),
                   paint);
    }
    for (const Sheet::Note& note : sheet.notes)
        drawApart(job, p, note.element, style.left, style.top + note.at * sheet.scale, sheet.scale * note.scale);
}

// The colour the whole sheet has: the @page rule's, else the document's.
gfx::Color paperOf(const Job& job, const Sheet& sheet) {
    bromath::Color c{};
    if (const auto it = sheet.style.own.find("background-color"); it != sheet.style.own.end())
        if (layout::DrawTraversal::tryParseColor(it->second, c) && c.a > 0) return render::toGfxColor(c);
    if (!job.whole) return {0, 0, 0, 0};
    for (const dom::Element* el : {job.doc.documentElement(), job.doc.body()}) {
        if (!el) continue;
        const std::string value(styleOf(el, "background-color"));
        c = {};
        if (value.empty() || !layout::DrawTraversal::tryParseColor(value, c) || c.a <= 0) continue;
        // Translucent, it is drawn once, with the boxes it is of.
        return c.a >= 1 ? render::toGfxColor(c) : gfx::Color{0, 0, 0, 0};
    }
    return {0, 0, 0, 0};
}

void drawSheet(Job& job, Painter& p, const Sheet& sheet, bool first, bool last) {
    const PageStyle& style = sheet.style;
    const gfx::Rect paper{-style.bleed, -style.bleed, style.width + style.bleed, style.height + style.bleed};
    if (const gfx::Color c = paperOf(job, sheet); c.a > 0) {
        gfx::Paint paint;
        paint.color = c;
        p.drawRect(paper, paint);
    }
    const float width = style.contentWidth() / sheet.scale, height = style.contentHeight() / sheet.scale;
    const int across = int(std::ceil(width)), down = int(std::ceil(height));

    const bool figures = !sheet.pieces.empty() && sheet.pieces.back().figure;
    for (size_t k = 0; k < sheet.pieces.size(); ++k) {
        const Piece& piece = sheet.pieces[k];
        const float high = (piece.to - piece.from) * piece.scale;
        if (high <= 0) continue;
        p.save();
        p.concat(gfx::Matrix::translate(style.left, style.top) * gfx::Matrix::scale(sheet.scale, sheet.scale));
        // The document's own edges may be drawn over into the margins.
        const float top = first && !figures && k == 0 ? (paper.top - style.top) / sheet.scale : piece.at;
        const float bottom = last && !figures && k + 1 == sheet.pieces.size() ? (paper.bottom - style.top) / sheet.scale : piece.at + high;
        p.clipRect({(paper.left - style.left) / sheet.scale, top, (paper.right - style.left) / sheet.scale, bottom});
        p.keepLines(style.top + piece.at * sheet.scale - 0.01f, style.top + (piece.at + high) * sheet.scale + 0.01f);
        float y = piece.at - piece.from;
        if (piece.scale != 1) {
            p.concat(gfx::Matrix::translate((1 - piece.scale) * width / 2, piece.at) *
                     gfx::Matrix::scale(piece.scale, piece.scale));
            y = -piece.from;
        }
        job.again = piece.repeated;
        scriptOf(job, across, down, false).play(p, y, job.again);
        p.restore();
    }
    p.keepLines(-1e30f, 1e30f);
    job.again = false;
    if (!sheet.notes.empty()) drawNotes(job, p, sheet);

    if (job.fixed.empty() || sheet.kind.blank) return;
    job.again = !first;
    p.save();
    p.concat(gfx::Matrix::translate(style.left, style.top) * gfx::Matrix::scale(sheet.scale, sheet.scale));
    scriptOf(job, across, down, true).play(p, 0, job.again);
    p.restore();
    job.again = false;
}

// ---- The file ---------------------------------------------------------------------------------

// Content as an object a page shows; 0 where there is nothing.
int formOf(Doc& doc, const PageStyle& style, Painter& p) {
    const Painter::Content c = p.finish();
    if (c.operators.empty()) return 0;
    std::string dict = "/Type /XObject /Subtype /Form /BBox [0 0 ";
    putNums(dict, {style.width, style.height});
    return doc.addStream(dict + "] /Resources " + c.resources, c.operators);
}

// The marks a sheet is cut and laid over another by, outside what bleeds.
std::string marksOf(const PageStyle& s) {
    if (!s.crop && !s.cross) return {};
    std::string out = "/Artifact BMC\n0 0 0 RG 0.5 w\n";
    const auto line = [&](float x0, float y0, float x1, float y1) {
        putNums(out, {x0, y0});
        out += "m ";
        putNums(out, {x1, y1});
        out += "l\n";
    };
    const float from = s.bleed + 4, to = s.bleed + 20;
    if (s.crop)
        for (const bool right : {false, true})
            for (const bool bottom : {false, true}) {
                const float x = right ? s.width : 0, y = bottom ? s.height : 0, dx = right ? 1.0f : -1.0f, dy = bottom ? 1.0f : -1.0f;
                line(x + dx * from, y, x + dx * to, y);
                line(x, y + dy * from, x, y + dy * to);
            }
    if (s.cross) {
        const float r = 5, away = s.bleed + 12;
        const std::pair<float, float> places[] = {
            {s.width / 2, -away}, {s.width / 2, s.height + away}, {-away, s.height / 2}, {s.width + away, s.height / 2}};
        for (const auto& [x, y] : places) {
            line(x - 8, y, x + 8, y);
            line(x, y - 8, x, y + 8);
            const float k = r * 0.5523f;
            putNums(out, {x + r, y});
            out += "m ";
            putNums(out, {x + r, y + k, x + k, y + r, x, y + r});
            out += "c ";
            putNums(out, {x - k, y + r, x - r, y + k, x - r, y});
            out += "c ";
            putNums(out, {x - r, y - k, x - k, y - r, x, y - r});
            out += "c ";
            putNums(out, {x + k, y - r, x + r, y - k, x + r, y});
            out += "c\n";
        }
    }
    return out + "S\nEMC\n";
}

// A sheet once it is drawn: its content's object, what it draws from, and its
// key in the parent tree, or -1.
struct Drawn {
    int content = 0, key = -1;
    std::string resources;
};

Drawn contentOf(Doc& doc, const PageStyle& style, Painter& p, int marginBoxes, Tags* tags, size_t sheet) {
    Painter::Content c = p.finish(marginBoxes);
    std::string all = "q\n0.75 0 0 -0.75 0 ";   // from CSS px, y down
    putNums(all, {style.height * 0.75});
    const std::string place = all + "cm\n", marks = marksOf(style);
    all = place + c.operators + "Q\n";
    if (!marks.empty()) all += place + marks + "Q\n";
    Drawn out;
    out.content = doc.addStream("", all);
    out.resources = std::move(c.resources);
    if (!tags) return out;
    for (const Painter::Content::Form& f : c.forms) tags->keep(f.key, sheet, f.object, f.marks);
    if (!c.marks.empty()) {
        out.key = tags->newKey();
        tags->keep(out.key, sheet, 0, c.marks);
    }
    return out;
}

std::string infoOf(const PrintOptions& o, const std::string& title) {
    std::string out = "<< ";
    const auto say = [&](const char* key, const std::string& value) {
        if (!value.empty()) out += std::string(key) + " " + textString(value) + " ";
    };
    say("/Title", title);
    say("/Author", o.author);
    say("/Subject", o.subject);
    say("/Keywords", o.keywords);
    say("/Creator", o.creator);
    out += "/Producer (bro) ";
    if (!o.created.empty()) out += "/CreationDate " + literal(o.created) + " ";
    return out + ">>";
}

} // namespace

bool print(dom::Document& doc, dom::Element* only, const PrintOptions& options, const PrintHost& host, std::string& out,
           std::string& error) {
    dom::Element* const root = only ? only : doc.documentElement();
    if (!root || !host.metrics || !host.renderer) {
        error = "there is no document to print";
        return false;
    }
    layout::settleImageLoads();
    Arts arts;
    takeArt(root, host, arts);

    const std::string title = options.title.empty() ? doc.title() : options.title;
    std::string language = options.language;
    if (language.empty() && doc.documentElement()) language = doc.documentElement()->getAttribute("lang");

    dom::PagedContent paged;
    AsPrinted state(doc, host, paged);
    const PageRules rules(doc.cascadeSheetSources(), doc.mediaContext());
    const auto styleOfPage = [&](const PageKind& kind) { return rules.of(kind, options.page); };

    Doc file;
    Fonts fonts(file, options.archive);
    Images images(file, host.renderer->gpu(), pictureFilesOf(doc, host.frameDocument), !options.archive);
    Tags tags;
    Pool pool{file, fonts, images, options.dpi, {}, {}};
    Job job{doc, root, only == nullptr, host, arts, state, pool, {}, {}, {}, 0, 0, 0};
    if (options.tagged) job.tags = &tags;
    Fields fields;
    if (options.forms) job.fields = &fields;
    Marks marks;
    std::vector<Sheet> sheets;
    std::vector<Drawn> drawn;
    const std::string ownFamily(doc.documentElement() ? styleOf(doc.documentElement(), "font-family") : std::string_view());
    const std::string family = ownFamily.empty() ? std::string("sans-serif") : ownFamily;

    Flow flow;
    float start = 0, wide = 0, laidWidth = -1, laidHeight = -1;
    const auto layOutFor = [&](const std::string& pageName) {
        const PageStyle base = styleOfPage(PageKind{pageName});
        const float w = std::max(8.0f, base.contentWidth()), h = std::max(8.0f, base.contentHeight());
        if (w == laidWidth && h == laidHeight) return;
        laidWidth = w, laidHeight = h;
        job.scripts.clear();
        if (clearLeaders(paged)) state.refill();
        state.layOut(w, h);
        fillLeaders(paged, *host.renderer, [&] {
            state.refill();
            state.layOut(w, h);
        });
        wide = w;
        if (only) {
            const dom::AbsoluteRect box = dom::absoluteBorderBox(root);
            const auto& b = root->layoutBox();
            job.left = box.x;
            job.originX = box.x - (b.contentRect.x - b.padding.left - b.border.left);
            job.originY = box.y - (b.contentRect.y - b.padding.top - b.border.top);
            start = box.y;
            wide = std::max(8.0f, std::min(box.width, 1e5f));
            if (wide < w) wide = w;   // no element is made larger than it is
        }
        findApart(job);
        flow = flowOf(root, job.originY);
    };

    const layout::PaintWaitsHold hold;
    RunningWidths running;
    // Cuts the document into sheets and, once there are `total` of them for
    // certain, draws them; 0: not yet.
    const auto run = [&](int total) {
        sheets.clear();
        marks = Marks();
        Carried carried;
        layOutFor("");
        for (size_t k = 0; k < flow.names.size(); ++k) {
            const std::string pageName = flow.names[k].name;
            layOutFor(pageName);
            if (k >= flow.names.size()) break;
            const bool final = k + 1 == flow.names.size();
            const float from = k == 0 ? start : flow.names[k].top;
            const float to = final ? std::max(flow.bottom, from) : flow.names[k + 1].top;
            const size_t begin = sheets.size();
            paginate(flow, from, to, wide, pageName, sideAt(flow, from), styleOfPage, sheets);
            carried.give(flow, k == 0 ? -1e30f : from, final ? 1e30f : to, sheets, begin);
            marks.collect(root, *host.metrics, Placing{sheets, begin, job.left, from, to, &flow.labels}, job.fixed, job.apart);
            if (total == 0) continue;
            for (size_t i = begin; i < sheets.size(); ++i) {
                const Sheet& sheet = sheets[i];
                // The margin boxes here, while what runs in them is laid out as it is now.
                Painter round(pool, sheet.style.width, sheet.style.height, false);
                job.again = true;
                drawMarginBoxes(round, *host.renderer, sheet, total, family, running,
                                [&](const dom::Element* el, float x, float y) { drawApart(job, round, el, x, y, sheet.scale); });
                job.again = false;
                const int boxes = formOf(file, sheet.style, round);
                for (bool backdrops = false, pictures = false;;) {
                    Painter p(pool, sheet.style.width, sheet.style.height, backdrops, sheet.style.bleed);
                    p.setTags(job.tags);
                    if (pictures) p.drawFiltersAsPictures();
                    fields.begin();
                    drawSheet(job, p, sheet, i == 0, final && i + 1 == sheets.size());
                    if ((!backdrops && p.wantedBackdrop()) || (!pictures && p.wantedPictures())) {
                        backdrops = backdrops || p.wantedBackdrop();
                        pictures = pictures || p.wantedPictures();
                        continue;
                    }
                    drawn.push_back(contentOf(file, sheet.style, p, boxes, job.tags, i));
                    fields.settle(pool, *host.renderer, i, sheet.style.height);
                    break;
                }
            }
        }
    };
    run(0);
    // Page numbers in the text can move what they count, and so can running
    // elements made to fit: until neither does. A number can lead to a page it
    // moves its target from; from the fourth turn on none moves anything.
    for (int turn = 0; turn < 12; ++turn) {
        bool changed = turn < 6 && fitRunning(*host.renderer, sheets, family, running, paged);
        if (paged.used) {
            std::unordered_map<std::string, int> numbers;
            marks.numbers(sheets, numbers);
            if (paged.pageCount != int(sheets.size()) || paged.pages != numbers) {
                paged.pageCount = int(sheets.size());
                paged.pages = std::move(numbers);
                changed = true;
            }
        }
        if (!changed) break;
        if (turn == 3)
            paged.advance = [&](const std::string& text, const htmlayout::css::ComputedStyle& style) {
                return advanceOf(text, style, *host.renderer);
            };
        state.refill();
        laidWidth = -1;
        run(0);
    }
    run(int(sheets.size()));

    const int tree = file.reserve();
    std::vector<int> pages;
    for (size_t i = 0; i < sheets.size(); ++i) pages.push_back(file.reserve());
    const int form = fields.write(file, pages, job.tags);
    for (size_t i = 0; i < sheets.size(); ++i) {
        const Sheet& sheet = sheets[i];
        std::string page = "<< /Type /Page /Parent " + Doc::ref(tree);
        const auto box = [&](const char* name, float past) {
            page += std::string(" /") + name + " [";
            putNums(page, {-past * 0.75, -past * 0.75, (sheet.style.width + past) * 0.75, (sheet.style.height + past) * 0.75});
            page += "]";
        };
        box("MediaBox", sheet.style.around());
        if (sheet.style.around() > 0) {
            box("BleedBox", sheet.style.bleed);
            box("TrimBox", 0);
        }
        page += " /Resources " + drawn[i].resources + " /Group << /S /Transparency /CS /DeviceRGB >> /Contents " +
                Doc::ref(drawn[i].content);
        if (drawn[i].key >= 0) page += " /StructParents " + std::to_string(drawn[i].key);
        std::string notes = options.links ? marks.annotations(file, i, sheets, pages, job.tags) : std::string();
        notes += fields.annotations(i);
        if (!notes.empty()) page += " /Annots [" + notes + "] /Tabs /S";
        file.set(pages[i], page + " >>");
    }
    if (!fonts.finish(error)) return false;

    std::string kids;
    for (const int page : pages) kids += Doc::ref(page) + " ";
    file.set(tree, "<< /Type /Pages /Count " + std::to_string(pages.size()) + " /Kids [" + kids + "] >>");
    std::string catalog = "<< /Type /Catalog /Pages " + Doc::ref(tree);
    if (const std::string labels = pageLabels(sheets); !labels.empty()) catalog += " /PageLabels " + Doc::ref(file.add(labels));
    if (form) catalog += " /AcroForm " + Doc::ref(form);
    if (options.outline)
        if (const int bookmarks = marks.outline(file, sheets, pages))
            catalog += " /Outlines " + Doc::ref(bookmarks) + " /PageMode /UseOutlines";
    if (job.tags)
        catalog += " /MarkInfo << /Marked true >> /StructTreeRoot " + Doc::ref(tags.write(file, root, pages, host.frameDocument));
    if (options.archive) {
        const bool accessible = job.tags && !title.empty() && !language.empty() && tags.accessible();
        catalog += " /Metadata " + Doc::ref(addMetadata(file, options, title, options.tagged ? 'A' : 'U', accessible)) +
                   " /OutputIntents [" + outputIntent(file) + "]";
    }
    if (!language.empty()) catalog += " /Lang " + textString(language);
    if (!title.empty() || flow.leftFirst)
        catalog += std::string(" /ViewerPreferences <<") + (title.empty() ? "" : " /DisplayDocTitle true") +
                   (flow.leftFirst ? " /Direction /R2L" : "") + " >>";
    const int top = file.add(catalog + " >>");
    out = file.finish(top, file.add(infoOf(options, title)));
    return true;
}

} // namespace bro::pdf::write
