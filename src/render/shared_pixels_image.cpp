#include "render/shared_pixels_image.h"

#include "util/yuv_to_rgb.h"

#include <include/core/SkCanvas.h>
#include <include/core/SkData.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkSamplingOptions.h>
#include <include/core/SkYUVAInfo.h>
#include <include/core/SkYUVAPixmaps.h>
#include <include/gpu/ganesh/GrDirectContext.h>
#include <include/gpu/ganesh/SkImageGanesh.h>

#include <memory>

namespace bro::render {

namespace {

struct Planes {
    const uint8_t *y, *u, *v;
    int strideY, strideC, chromaH;
    explicit Planes(const SharedPixels& px)
        : strideY(px.width), strideC((px.width + 1) / 2), chromaH((px.height + 1) / 2) {
        y = px.i420;
        u = y + size_t(strideY) * size_t(px.height);
        v = u + size_t(strideC) * size_t(chromaH);
    }
};

} // namespace

sk_sp<SkImage> makeSharedPixelsImage(const SharedPixels& px) {
    if (!px.data() || px.width <= 0 || px.height <= 0) return nullptr;
    const size_t rowBytes = size_t(px.width) * 4;
    if (px.i420) {
        const Planes p(px);
        sk_sp<SkData> pixels = SkData::MakeUninitialized(rowBytes * size_t(px.height));
        util::i420ToRgba(p.y, p.u, p.v, p.strideY, p.strideC, p.strideC, px.width, px.height,
                         static_cast<uint8_t*>(pixels->writable_data()), static_cast<int>(rowBytes), px.bt709);
        return SkImages::RasterFromData(
            SkImageInfo::Make(px.width, px.height, kRGBA_8888_SkColorType, kOpaque_SkAlphaType), std::move(pixels),
            rowBytes);
    }
    // The image's data releases a heap copy of the owner: the pixels live as
    // long as any SkImage (or texture upload in flight) still refers to them.
    auto* keep = new std::shared_ptr<const void>(px.owner);
    sk_sp<SkData> data = SkData::MakeWithProc(
        px.rgba, rowBytes * size_t(px.height),
        [](const void*, void* ctx) { delete static_cast<std::shared_ptr<const void>*>(ctx); }, keep);
    const SkImageInfo info = SkImageInfo::Make(px.width, px.height, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
    return SkImages::RasterFromData(info, std::move(data), rowBytes);
}

sk_sp<SkImage> makePlanarTexture(GrDirectContext* context, const SharedPixels& px, bool mipmaps) {
    if (!context || !px.i420 || px.width <= 0 || px.height <= 0) return nullptr;
    const Planes p(px);
    const SkYUVAInfo info({px.width, px.height}, SkYUVAInfo::PlaneConfig::kY_U_V, SkYUVAInfo::Subsampling::k420,
                          px.bt709 ? kRec709_Limited_SkYUVColorSpace : kRec601_Limited_SkYUVColorSpace);
    auto plane = [](const uint8_t* at, int w, int h) {
        return SkPixmap(SkImageInfo::Make(w, h, kAlpha_8_SkColorType, kPremul_SkAlphaType), at, size_t(w));
    };
    const SkPixmap planes[SkYUVAInfo::kMaxPlanes] = {plane(p.y, p.strideY, px.height), plane(p.u, p.strideC, p.chromaH),
                                                     plane(p.v, p.strideC, p.chromaH), {}};
    const SkYUVAPixmaps pixmaps = SkYUVAPixmaps::FromExternalPixmaps(info, planes);
    if (!pixmaps.isValid()) return nullptr;
    // Made one RGBA texture here, on the GPU, so that its mips are of the
    // colours and it draws as any other picture does.
    const sk_sp<SkImage> separate = SkImages::TextureFromYUVAPixmaps(context, pixmaps);
    if (!separate) return nullptr;
    return SkImages::TextureFromImage(context, separate, mipmaps ? skgpu::Mipmapped::kYes : skgpu::Mipmapped::kNo,
                                      skgpu::Budgeted::kYes);
}

SkSamplingOptions imageSamplingOptions(ImageSampling sampling, bool mipmaps) {
    if (sampling == ImageSampling::Pixelated)
        return SkSamplingOptions(SkFilterMode::kNearest, SkMipmapMode::kNone);
    return SkSamplingOptions(SkFilterMode::kLinear, mipmaps ? SkMipmapMode::kLinear : SkMipmapMode::kNone);
}

void drawSharedPixelsImage(SkCanvas* canvas, const sk_sp<SkImage>& image, float sx, float sy, float sw, float sh,
                           float x, float y, float w, float h, ImageSampling sampling, bool mipmaps) {
    if (!canvas || !image || sw <= 0 || sh <= 0 || w <= 0 || h <= 0) return;
    // Never a texel from outside a source rect that is part of the image: the
    // kitty placeholder cells of one image are drawn as abutting pieces.
    const bool whole = sx <= 0 && sy <= 0 && sx + sw >= image->width() && sy + sh >= image->height();
    canvas->drawImageRect(image, SkRect::MakeXYWH(sx, sy, sw, sh), SkRect::MakeXYWH(x, y, w, h),
                          imageSamplingOptions(sampling, mipmaps && whole), nullptr,
                          whole ? SkCanvas::kFast_SrcRectConstraint : SkCanvas::kStrict_SrcRectConstraint);
}

} // namespace bro::render
