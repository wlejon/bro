// Replaced-element and inner-content painting for DrawTraversal
// (form controls, video, terminal, remote view, <img>, ::before/::after/children).

#include "layout/draw_traversal_internal.h"
#include "layout/el_input.h"
#include "layout/el_remote_view.h"
#include "layout/el_select.h"
#include "layout/el_terminal.h"
#include "layout/el_textarea.h"
#include "layout/el_video.h"
#include "layout/line_clamp.h"
#include "layout/svg_image.h"
#include "dom/element_geometry.h"
#include "render/image_store.h"

#include <algorithm>
#include <cstdlib>
#include <sstream>

namespace bro::layout {

void DrawTraversal::paintReplacedContent(dom::Element* elem,
                                         const htmlayout::css::ComputedStyle& style,
                                         const htmlayout::layout::LayoutBox& box,
                                         float offsetX, float offsetY) {
    auto* inputCtrl = elem->inputControl();
    // A form control paints its value, label and state, which reach it
    // through attributes and restyles (stamped). While it has focus (or
    // a range thumb is dragged) it also paints a caret, a selection and
    // its own scroll, which move with no stamp: then it is recorded every
    // pass. It notes where it was drawn in the document for its overlays
    // (IME, popups), so it is never moved for a document scroll.
    if (inputCtrl || elem->textareaControl() || elem->selectControl()) {
        spanPinned_ = true;
        const bool live = (inputCtrl && (inputCtrl->isFocused() || inputCtrl->isDragging())) ||
                          (elem->textareaControl() && elem->textareaControl()->isFocused());
        if (live) noteVolatile(SpanMiss::Control);
    }
    if (elem->videoControl()) noteVolatile(SpanMiss::Video);
    if (inputCtrl) {
        inputCtrl->draw(renderer_, box, style, offsetX, offsetY,
                        rootOffsetX_, rootOffsetY_);
    }
    auto* textareaCtrl = elem->textareaControl();
    if (textareaCtrl) {
        textareaCtrl->draw(renderer_, box, style, offsetX, offsetY,
                           rootOffsetX_, rootOffsetY_);
    }
    auto* selectCtrl = elem->selectControl();
    if (selectCtrl) {
        selectCtrl->draw(renderer_, box, style, offsetX, offsetY,
                         rootOffsetX_, rootOffsetY_);
    }
    auto* videoCtrl = elem->videoControl();
    if (videoCtrl) {
        std::string videoFit = "fill";
        if (auto ofIt = style.find("object-fit"); ofIt != style.end() && !ofIt->second.empty())
            videoFit = ofIt->second;
        videoCtrl->draw(renderer_, elem, box, offsetX, offsetY, videoFit);
    }
    if (auto* termCtrl = elem->terminalControl()) {
        noteVolatile(terminalLayers_ && layerBreakCb_ ? SpanMiss::LayerBreak : SpanMiss::Terminal);
        if (terminalLayers_ && layerBreakCb_) {
            LayerBreak lb;
            lb.element = elem;
            lb.localX = box.contentRect.x + offsetX, lb.localY = box.contentRect.y + offsetY;
            lb.localW = box.contentRect.width, lb.localH = box.contentRect.height;
            const auto cb = dom::absoluteContentBox(elem);
            lb.quad.x = cb.x + rootOffsetX_;
            lb.quad.y = cb.y + rootOffsetY_;
            lb.quad.w = cb.width;
            lb.quad.h = cb.height;
            if (!quadClipRect(elem, lb.quad.clipX, lb.quad.clipY, lb.quad.clipW, lb.quad.clipH))
                lb.quad.clipW = lb.quad.clipH = -1.0f;
            lb.source = render::TerminalLayerSource{termCtrl->layerId()};
            if (lb.quad.w > 0 && lb.quad.h > 0) layerBreakCb_(lb);
        } else {
            termCtrl->draw(renderer_, box.contentRect.x + offsetX, box.contentRect.y + offsetY,
                           box.contentRect.width, box.contentRect.height);
        }
    }
    if (auto* remoteCtrl = elem->remoteViewControl()) {
        noteVolatile(SpanMiss::LayerBreak);
        if (layerBreakCb_) {
            LayerBreak lb;
            lb.element = elem;
            lb.localX = box.contentRect.x + offsetX, lb.localY = box.contentRect.y + offsetY;
            lb.localW = box.contentRect.width, lb.localH = box.contentRect.height;
            const auto cb = dom::absoluteContentBox(elem);
            lb.quad.x = cb.x + rootOffsetX_;
            lb.quad.y = cb.y + rootOffsetY_;
            lb.quad.w = cb.width;
            lb.quad.h = cb.height;
            if (!quadClipRect(elem, lb.quad.clipX, lb.quad.clipY, lb.quad.clipW, lb.quad.clipH))
                lb.quad.clipW = lb.quad.clipH = -1.0f;
            lb.source = render::RemoteViewLayerSource{remoteCtrl->viewId()};
            if (lb.quad.w > 0 && lb.quad.h > 0) layerBreakCb_(lb);
        }
    }
    // <img> replaced content.
    const std::string& tag = elem->tagName();
    if (tag == "img" || tag == "IMG") {
        std::string src = elem->getAttribute("src");
        if (!src.empty()) {
            auto pic = elementPaintImage(elem, styleImageOriented(style));
            if (pic && (pic->isSvg ? !pic->svgMarkup.empty() : !pic->rgba.empty())) {
                float ix = box.contentRect.x + offsetX;
                float iy = box.contentRect.y + offsetY;
                float iw = box.contentRect.width;
                float ih = box.contentRect.height;
                if (iw > 0 && ih > 0) {
                    float dx = ix, dy = iy, dw = iw, dh = ih;
                    float imgW = static_cast<float>(pic->width);
                    float imgH = static_cast<float>(pic->height);
                    std::string fit = "fill";
                    if (auto ofIt = style.find("object-fit"); ofIt != style.end() && !ofIt->second.empty())
                        fit = ofIt->second;
                    bool needClip = false;
                    if (fit != "fill" && imgW > 0 && imgH > 0) {
                        float fitScale = 1.0f;
                        if (fit == "contain") {
                            fitScale = std::min(iw / imgW, ih / imgH);
                        } else if (fit == "cover") {
                            fitScale = std::max(iw / imgW, ih / imgH);
                        } else if (fit == "none") {
                            fitScale = 1.0f;
                        } else if (fit == "scale-down") {
                            fitScale = std::min(1.0f, std::min(iw / imgW, ih / imgH));
                        }
                        dw = imgW * fitScale;
                        dh = imgH * fitScale;

                        float fx = 0.5f, fy = 0.5f;
                        if (auto opIt = style.find("object-position");
                            opIt != style.end() && !opIt->second.empty()) {
                            std::istringstream iss(opIt->second);
                            std::string t1, t2;
                            iss >> t1; iss >> t2;
                            auto axisFrac = [](const std::string& tok, bool isX, float def) -> float {
                                if (tok.empty()) return def;
                                if (tok == "left")   return isX ? 0.0f : def;
                                if (tok == "right")  return isX ? 1.0f : def;
                                if (tok == "top")    return isX ? def : 0.0f;
                                if (tok == "bottom") return isX ? def : 1.0f;
                                if (tok == "center") return 0.5f;
                                if (tok.back() == '%')
                                    return std::strtof(tok.c_str(), nullptr) / 100.0f;
                                return def;
                            };
                            fx = axisFrac(t1, true, 0.5f);
                            fy = axisFrac(t2.empty() ? t1 : t2, false, 0.5f);
                        }
                        dx = ix + (iw - dw) * fx;
                        dy = iy + (ih - dh) * fy;
                        needClip = (dw > iw + 0.5f) || (dh > ih + 0.5f) ||
                                   dx < ix - 0.5f || dy < iy - 0.5f;
                    }

                    if (needClip) { renderer_->save(); renderer_->setClip(ix, iy, iw, ih); }
                    if (pic->isSvg) {
                        paintSvgImage(renderer_, *pic, dx, dy, dw, dh);
                    } else {
                        renderer_->drawPicture(render::pictureOf(pic), 0, 0, imgW, imgH,
                                                    dx, dy, dw, dh, styleImageSampling(style));
                    }
                    if (needClip) renderer_->restore();
                }
            }
        }
    }
}

void DrawTraversal::paintContent(dom::Element* elem, const htmlayout::css::ComputedStyle& style,
                                 const htmlayout::layout::LayoutBox& box, bool visible, float childOffsetX,
                                 float childOffsetY) {
    if (visible && !box.partBoxes.empty()) paintPartBoxes(elem, box, childOffsetX, childOffsetY);
    if (visible) drawPseudo(elem, "before", childOffsetX, childOffsetY);

    if (!elem->textareaControl() && !elem->selectControl()) {
        std::vector<dom::Node*> floatedChildren;
        for (auto* child : elem->composedChildNodes()) {
            if (child && child->nodeType() == dom::NodeType::Element) {
                auto& cs = static_cast<dom::Element*>(child)->computedStyle();
                auto fIt = cs.find("float");
                if (fIt != cs.end() && fIt->second != "none" &&
                    !fIt->second.empty()) {
                    floatedChildren.push_back(child);
                    continue;
                }
            }
            drawNode(child, childOffsetX, childOffsetY);
        }
        for (auto* child : floatedChildren)
            drawNode(child, childOffsetX, childOffsetY);
    }

    if (visible) drawPseudo(elem, "after", childOffsetX, childOffsetY);

    if (visible && box.textTruncated) {
        for (const auto& run : box.textRuns) {
            if (run.srcStart != htmlayout::layout::kContainerEllipsisSrc ||
                run.text.empty())
                continue;
            render::FontRef fontRef = getFontRef(elem);
            float ascent = std::round(renderer_->measureText("", fontRef).ascent);
            bromath::Color color = cfromColor8({0, 0, 0, 255});
            auto cIt = style.find("color");
            if (cIt != style.end()) tryParseColor(cIt->second, color);
            renderer_->drawText(run.text, childOffsetX + run.x,
                                childOffsetY + run.y + ascent, fontRef, color);
        }
    }
}

} // namespace bro::layout
