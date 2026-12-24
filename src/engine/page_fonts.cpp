// The page's fonts: its sheets' @font-face faces and the ones a script made
// (document.fonts.add), registered on every renderer. A renderer's faces are only
// ever added to, and of two with the same family, weight and style it draws the first.
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/app_loader.h"

#include "dom/document.h"
#include "render/system_font_mgr.h"
#include "render/renderer.h"
#include "util/log.h"
#include "util/subresource_access.h"

#include "include/core/SkData.h"

#include <algorithm>
#include <cstring>
#ifdef _WIN32
#include <fstream>
#endif

namespace bro::engine {

namespace {

const std::vector<std::string> sourcesOf(const htmlayout::css::FontFaceRule& ff) {
    return ff.sources.empty() ? std::vector<std::string>{ff.src} : ff.sources;
}

// What tells one @font-face rule from another: a rule is loaded once however
// often the cascade is rebuilt.
std::string keyOf(const htmlayout::css::FontFaceRule& ff) {
    std::string key = ff.family + '\n' + std::to_string(ff.weight) + (ff.italic ? "i\n" : "\n") + ff.baseUrl;
    for (const std::string& src : sourcesOf(ff)) key += '\n' + src;
    return key;
}

} // namespace

// Bring the loaded faces in line with the sheets': rules that arrived are
// loaded, a script's stay. Runs when the page loads.
void Engine::Impl::loadCustomFonts() {
    if (!document_ || !renderer_) return;
    const std::string basePath = document_->basePath();
    std::vector<LoadedFont> next;
    for (const auto& ff : document_->cascade().fontFaces()) {
        const std::string key = keyOf(ff);
        if (failedFonts_.contains(key)) continue;
        const auto sameRule = [&](const LoadedFont& lf) { return lf.source == key; };
        if (std::any_of(next.begin(), next.end(), sameRule)) continue;
        if (auto it = std::find_if(loadedFonts_.begin(), loadedFonts_.end(), sameRule); it != loadedFonts_.end()) {
            next.push_back(*it);
            continue;
        }
        // The src list's usable entries in order (htmlayout drops eot/svg):
        // the first that can be read and is a font is the face. Each is
        // relative to the sheet that declared the rule (its directory,
        // through @import too); a sheet with no base is the document's.
        LoadedFont font;
        bool ok = false;
        for (const std::string& src : sourcesOf(ff)) {
            const std::string path = AppLoader::resolvePath(ff.baseUrl.empty() ? basePath : ff.baseUrl, src, &assetMounts_);
            if ((ok = readFontFace(ff, path, font))) break;
        }
        if (!ok) {
            failedFonts_.insert(key);
            continue;
        }
        font.source = key;
        font.id = nextFontId_++;
        next.push_back(std::move(font));
    }
    for (const LoadedFont& lf : loadedFonts_)
        if (lf.source.empty()) next.push_back(lf);
    setLoadedFonts(std::move(next));
}

// The same, only when the cascade was rebuilt since: a <style> added, a sheet
// changed. After every style pass, before the layout that measures with them.
void Engine::Impl::syncPageFonts() {
    if (!document_) return;
    const uint64_t generation = document_->cascade().generation();
    if (generation == fontsCascadeGeneration_) return;
    fontsCascadeGeneration_ = generation;
    loadCustomFonts();
}

// Make `next` the page's fonts: nothing when they are the ones it has.
void Engine::Impl::setLoadedFonts(std::vector<LoadedFont> next) {
    if (std::equal(next.begin(), next.end(), loadedFonts_.begin(), loadedFonts_.end(),
                   [](const LoadedFont& a, const LoadedFont& b) { return a.id == b.id; }))
        return;
    if (renderer_)
        for (const LoadedFont& lf : next) {
            const bool known = std::any_of(loadedFonts_.begin(), loadedFonts_.end(), [&](const LoadedFont& had) { return had.id == lf.id; });
            if (!known) renderer_->registerCustomFont(lf.family, {lf.keep, lf.data, lf.size}, lf.weight, lf.italic);
        }
    {
        std::lock_guard<std::mutex> flk(loadedFontsMu_);
        loadedFonts_ = std::move(next);
        loadedFontsEpoch_.fetch_add(1, std::memory_order_release);
    }
    // Text everywhere may be another size now.
    if (document_) document_->markDirty();
}

const std::vector<LoadedFont>& Engine::loadedFonts() const {
    return impl_->loadedFonts_;
}

bool Engine::readableFont(const uint8_t* data, size_t size) {
    if (!data || !size) return false;
    auto owned = std::make_shared<std::vector<uint8_t>>(data, data + size);
    const void* at = owned->data();
    return render::makeTypefaceFromBytes(std::move(owned), at, size) != nullptr;
}

uint64_t Engine::addFontFace(const std::string& family, int weight, bool italic, const uint8_t* data, size_t size) {
    if (!readableFont(data, size)) return 0;
    auto owned = std::make_shared<std::vector<uint8_t>>(data, data + size);
    LoadedFont font;
    font.family = family;
    font.weight = weight;
    font.italic = italic;
    font.data = owned->data();
    font.size = size;
    font.keep = std::move(owned);
    font.id = impl_->nextFontId_++;
    const uint64_t id = font.id;
    std::vector<LoadedFont> next = impl_->loadedFonts_;
    next.push_back(std::move(font));
    impl_->setLoadedFonts(std::move(next));
    return id;
}

// One @font-face source: true when its file was read and is a font.
bool Engine::Impl::readFontFace(const htmlayout::css::FontFaceRule& ff, const std::string& path, LoadedFont& out) {
    // The sheet named the file or URL: the host's access gate decides
    // whether it may be read or fetched (util/subresource_access.h).
    if (const std::string refused = util::subresourceRefusal(path); !refused.empty()) {
        LOG_WARN("@font-face '%s': %s", ff.family.c_str(), refused.c_str());
        return false;
    }

    // One copy of the bytes, shared by the UI, layout and raster
    // renderers. Mapped read-only where a mapping does not lock the file
    // (it would block saving the font during hot reload on Windows), so
    // its pages are page cache, shared with every process using the font.
#ifdef _WIN32
    sk_sp<SkData> bytes;
    {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (file.is_open()) {
            const auto size = static_cast<size_t>(file.tellg());
            file.seekg(0, std::ios::beg);
            auto owned = SkData::MakeUninitialized(size);
            if (file.read(static_cast<char*>(owned->writable_data()), static_cast<std::streamsize>(size)))
                bytes = std::move(owned);
        }
    }
#else
    sk_sp<SkData> bytes = SkData::MakeFromFileName(path.c_str());
#endif
    if (!bytes || bytes->size() == 0) {
        LOG_WARN("Failed to load @font-face '%s' from '%s'", ff.family.c_str(), path.c_str());
        return false;
    }
    const void* data = bytes->data();
    const size_t size = bytes->size();
    std::shared_ptr<const void> keep(data, [bytes](const void*) mutable { bytes.reset(); });
    if (!render::makeTypefaceFromBytes(keep, data, size)) {
        LOG_WARN("@font-face '%s': '%s' is not a font the renderer reads", ff.family.c_str(), path.c_str());
        return false;
    }
    LOG_INFO("Loaded @font-face '%s' from '%s'", ff.family.c_str(), path.c_str());
    out.family = ff.family;
    out.weight = ff.weight;
    out.italic = ff.italic;
    out.keep = std::move(keep);
    out.data = data;
    out.size = size;
    return true;
}

} // namespace bro::engine
