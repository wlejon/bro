// The page's fonts: its sheets' @font-face faces and the ones a script made
// (document.fonts.add), handed as one set to every renderer. Of two with the same
// family, weight and style a character is drawn with the later one that has it.
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/app_loader.h"

#include "dom/document.h"
#include "dom/element.h"
#include "gfx/font.h"
#include "render/font_family.h"
#include "render/font_generation.h"
#include "render/renderer.h"
#include "util/log.h"
#include "util/load_timing.h"
#include "util/object_url.h"
#include "util/remote_asset.h"
#include "util/resource_interceptor.h"
#include "util/subresource_access.h"

#include <algorithm>
#include <cstring>
#ifdef _WIN32
#include <fstream>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace bro::engine {

namespace {

const std::vector<std::string> sourcesOf(const htmlayout::css::FontFaceRule& ff) {
    return ff.sources.empty() ? std::vector<std::string>{ff.src} : ff.sources;
}

// What tells one @font-face rule from another: a rule is loaded once however
// often the cascade is rebuilt.
std::string keyOf(const htmlayout::css::FontFaceRule& ff) {
    std::string key = ff.family + '\n' + std::to_string(ff.weight) + '-' + std::to_string(ff.weightMax) +
                      (ff.italic ? "i\n" : "\n") + htmlayout::css::unicodeRangeText(ff.unicodeRange);
    for (const float v : {ff.stretch, ff.stretchMax, ff.sizeAdjust, ff.ascentOverride, ff.descentOverride, ff.lineGapOverride})
        key += ' ' + std::to_string(v);
    key += '\n' + ff.featureSettings + '\n' + ff.variationSettings + '\n' + ff.display + '\n' + ff.baseUrl;
    for (const std::string& src : sourcesOf(ff)) key += '\n' + src;
    return key;
}

// The face in a font file's bytes, which are copied; null when they are none.
gfx::FaceRef faceOf(const uint8_t* data, size_t size) {
    if (!data || !size) return nullptr;
    auto owned = std::make_shared<std::vector<uint8_t>>(data, data + size);
    const void* at = owned->data();
    return gfx::loadFontFile(std::move(owned), at, size);
}

std::string languageOf(const dom::Document& document) {
    const dom::Element* const root = document.documentElement();
    return root ? root->getAttribute("lang") : std::string();
}

// A source as a log line names it: a data: URL is its first characters.
std::string named(const std::string& src) {
    return src.size() > 200 ? src.substr(0, 60) + "..." : src;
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
            if (src.starts_with("data:") || util::isObjectURL(src)) {
                std::vector<uint8_t> bytes;
                if (util::inlineURLBytes(src, bytes)) font.face = faceOf(bytes.data(), bytes.size());
                if ((ok = font.face != nullptr)) break;
                LOG_WARN("@font-face '%s': '%s' is not a font the renderer reads", ff.family.c_str(), named(src).c_str());
                continue;
            }
            const std::string path = AppLoader::resolvePath(ff.baseUrl.empty() ? basePath : ff.baseUrl, src, &assetMounts_);
            if ((ok = readFontFace(ff, path, font))) break;
        }
        if (!ok) {
            failedFonts_.insert(key);
            continue;
        }
        font.family = ff.family;
        font.says = ff;
        font.page = std::make_shared<render::PageFace>(font.face, font.says);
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
    if (generation == fontsCascadeGeneration_) {
        // Its language chooses among fonts too, and may be set anew.
        if (renderer_ && languageOf(*document_) != (fontFaces_ ? fontFaces_->language : std::string())) setLoadedFonts(loadedFonts_);
        return;
    }
    fontsCascadeGeneration_ = generation;
    loadCustomFonts();
}

// Make `next` the page's fonts: nothing when they are the ones it has.
void Engine::Impl::setLoadedFonts(std::vector<LoadedFont> next) {
    render::FamilyRules rules;
    if (document_) rules = {document_->cascade().fontPalettes(), document_->cascade().fontFeatureValues()};
    const bool sameRules = rules == (fontFaces_ && fontFaces_->rules ? *fontFaces_->rules : render::FamilyRules{});
    const std::string language = document_ ? languageOf(*document_) : std::string();
    const bool sameLanguage = language == (fontFaces_ ? fontFaces_->language : std::string());
    if (sameRules && sameLanguage && std::equal(next.begin(), next.end(), loadedFonts_.begin(), loadedFonts_.end(),
                                [](const LoadedFont& a, const LoadedFont& b) { return a.id == b.id; }))
        return;
    auto faces = std::make_shared<render::FontFaceList>();
    faces->rules = std::make_shared<const render::FamilyRules>(std::move(rules));
    faces->language = language;
    for (const LoadedFont& lf : next)
        faces->faces.push_back({lf.family, lf.says.weight, lf.says.weightMax, lf.says.italic, lf.page, lf.says.stretch, lf.says.stretchMax});
    loadedFonts_ = std::move(next);
    {
        std::lock_guard<std::mutex> flk(loadedFontsMu_);
        fontFaces_ = std::move(faces);
        loadedFontsEpoch_.fetch_add(1, std::memory_order_release);
    }
    if (renderer_) renderer_->setFontFaces(fontFaces_);
    // Text everywhere may be another size now.
    if (document_) document_->markDirty();
}

const std::vector<LoadedFont>& Engine::loadedFonts() const {
    return impl_->loadedFonts_;
}

bool Engine::readableFont(const uint8_t* data, size_t size) {
    return faceOf(data, size) != nullptr;
}

uint64_t Engine::addFontFace(const std::string& family, const htmlayout::css::FontFaceDescriptors& says, const uint8_t* data,
                             size_t size) {
    LoadedFont font;
    font.face = faceOf(data, size);
    if (!font.face) return 0;
    font.family = family;
    font.says = says;
    font.page = std::make_shared<render::PageFace>(font.face, says);
    font.id = impl_->nextFontId_++;
    const uint64_t id = font.id;
    std::vector<LoadedFont> next = impl_->loadedFonts_;
    next.push_back(std::move(font));
    impl_->setLoadedFonts(std::move(next));
    return id;
}

void Engine::removeFontFace(uint64_t id) {
    std::vector<LoadedFont> next = impl_->loadedFonts_;
    std::erase_if(next, [id](const LoadedFont& lf) { return lf.id == id && lf.source.empty(); });
    impl_->setLoadedFonts(std::move(next));
}

// One @font-face source: true when its file was read and is a font.
bool Engine::Impl::readFontFace(const htmlayout::css::FontFaceRule& ff, const std::string& path, LoadedFont& out) {
    // The sheet named the file or URL: the host's access gate decides
    // whether it may be read or fetched (util/subresource_access.h).
    if (const std::string refused = util::subresourceRefusal(path); !refused.empty()) {
        LOG_WARN("@font-face '%s': %s", ff.family.c_str(), refused.c_str());
        return false;
    }

    // Mapped read-only where a mapping does not lock the file (it would block
    // saving the font during hot reload on Windows), so its pages are page
    // cache, shared with every process using the font.
    std::shared_ptr<const void> keep;
    const void* data = nullptr;
    size_t size = 0;
    util::LoadTimer timer(path, util::ResourceKind::Font);
    if (auto answer = util::interceptResource(path, util::ResourceKind::Font)) {
        timer.loaded(answer->bytes.size());
        // A service worker's answer (util/resource_interceptor.h).
        out.face = answer->failed ? nullptr
                                  : faceOf(reinterpret_cast<const uint8_t*>(answer->bytes.data()), answer->bytes.size());
        if (!out.face) {
            LOG_WARN("@font-face '%s': the service worker answered '%s' with no font", ff.family.c_str(), path.c_str());
            return false;
        }
        return true;
    }
    if (util::isHttpUrl(path)) {
        auto owned = std::make_shared<std::string>(util::fetchRemoteCached(path));
        data = owned->data();
        size = owned->size();
        keep = std::move(owned);
    } else
#ifdef _WIN32
    if (std::ifstream file(path, std::ios::binary | std::ios::ate); file.is_open()) {
        auto owned = std::make_shared<std::vector<char>>(static_cast<size_t>(file.tellg()));
        file.seekg(0, std::ios::beg);
        if (file.read(owned->data(), static_cast<std::streamsize>(owned->size()))) {
            data = owned->data();
            size = owned->size();
            keep = std::move(owned);
        }
    }
#else
    if (const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC); fd >= 0) {
        struct stat st {};
        if (::fstat(fd, &st) == 0 && st.st_size > 0) {
            void* const at = ::mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
            if (at != MAP_FAILED) {
                data = at;
                size = static_cast<size_t>(st.st_size);
                keep = std::shared_ptr<const void>(at, [size](const void* p) { ::munmap(const_cast<void*>(p), size); });
            }
        }
        ::close(fd);
    }
#endif
    if (!size) {
        LOG_WARN("Failed to load @font-face '%s' from '%s'", ff.family.c_str(), path.c_str());
        return false;
    }
    timer.loaded(size);
    out.face = gfx::loadFontFile(std::move(keep), data, size);
    if (!out.face) {
        LOG_WARN("@font-face '%s': '%s' is not a font the renderer reads", ff.family.c_str(), path.c_str());
        return false;
    }
    LOG_INFO("Loaded @font-face '%s' from '%s'", ff.family.c_str(), path.c_str());
    return true;
}

} // namespace bro::engine
