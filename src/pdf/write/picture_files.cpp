#include "pdf/write/picture_files.h"

#include "dom/document.h"
#include "dom/element.h"
#include "pdf/write/marks.h"
#include "render/image_source.h"
#include "render/image_store.h"
#include "util/object_url.h"
#include "util/remote_asset.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::pdf::write {

namespace {

std::string textOf(const std::vector<uint8_t>& bytes) {
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

bool isJpeg(const std::string& bytes) {
    return bytes.size() > 3 && bytes[0] == '\xFF' && bytes[1] == '\xD8' && bytes[2] == '\xFF';
}

std::string bytesOf(const render::ImageSource& from) {
    switch (from.kind) {
    case render::ImageSource::Kind::File: {
        std::ifstream f(std::filesystem::path(std::u8string(from.path.begin(), from.path.end())), std::ios::binary);
        // Only a JPEG is wanted: the rest of any other is not read.
        std::string bytes(3, '\0');
        if (!f.read(bytes.data(), 3) || bytes != "\xFF\xD8\xFF") return {};
        bytes.append(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        return bytes;
    }
    case render::ImageSource::Kind::Bytes: return from.bytes ? textOf(*from.bytes) : std::string();
    case render::ImageSource::Kind::Data: {
        std::vector<uint8_t> bytes;
        return util::inlineURLBytes(from.url, bytes) ? textOf(bytes) : std::string();
    }
    case render::ImageSource::Kind::Remote: return util::fetchRemoteCached(from.url);
    default: return {};
    }
}

struct Finder {
    dom::Document& doc;
    std::function<dom::Document*(dom::Element*)> frameDocument;
    // Resolved once: that looks at the file system.
    std::unordered_map<std::string, render::ImageSource> sources;

    const render::ImageSource& source(const std::string& url, const std::string& base, bool oriented) {
        const auto [it, fresh] = sources.try_emplace(base + '\n' + url + (oriented ? "\n1" : "\n0"));
        if (fresh) it->second = render::resolveImageSource(url, base, oriented);
        return it->second;
    }

    // The source of picture `id`, if it is what `url` names.
    const render::ImageSource* match(uint64_t id, const std::string& url, const std::string& base) {
        for (const bool oriented : {true, false}) {
            const render::ImageSource& s = source(url, base, oriented);
            if (s.kind == render::ImageSource::Kind::None) return nullptr;
            const std::shared_ptr<render::ImageRequest> request = render::ImageStore::instance().find(s.key);
            const std::shared_ptr<const render::DecodedImage> image = request ? request->image() : nullptr;
            if (image && image->id == id) return &s;
        }
        return nullptr;
    }

    const render::ImageSource* find(dom::Document& in, uint64_t id, int depth) {
        const render::ImageSource* found = nullptr;
        walkElements(in.documentElement(), [&](dom::Element* el) {
            if (found) return false;
            const std::string& base = in.basePath();
            if (const auto& request = el->imageRequest()) {
                const std::shared_ptr<const render::DecodedImage> image = request->image();
                if (image && image->id == id) {
                    const std::string& probed = el->imageProbedSrc();
                    found = &source(probed.empty() ? el->getAttribute("src") : probed, base, image->oriented);
                    return false;
                }
                found = match(id, el->getAttribute("src"), base);
            }
            for (const char* name : {"background-image", "border-image-source", "list-style-image", "mask-image", "content"}) {
                if (found) break;
                const auto it = el->computedStyle().find(name);
                if (it == el->computedStyle().end()) continue;
                const std::string& value = it->second;
                for (size_t at = value.find("url("); at != std::string::npos && !found; at = value.find("url(", at + 4)) {
                    size_t from = value.find_first_not_of(" \t\"'", at + 4);
                    if (from == std::string::npos) break;
                    const char before = value[from - 1];
                    size_t to = value.find(before == '"' || before == '\'' ? before : ')', from);
                    if (to == std::string::npos) break;
                    while (to > from && value[to - 1] == ' ') --to;
                    found = match(id, value.substr(from, to - from), base);
                }
            }
            if (!found && el->iframeDoc() && frameDocument && depth < 8)
                if (dom::Document* inner = frameDocument(el)) found = find(*inner, id, depth + 1);
            return !found;
        });
        return found;
    }
};

} // namespace

PictureFiles pictureFilesOf(dom::Document& doc, std::function<dom::Document*(dom::Element*)> frameDocument) {
    auto finder = std::make_shared<Finder>(Finder{doc, std::move(frameDocument), {}});
    return [finder](uint64_t id) {
        PictureFile out;
        const render::ImageSource* source = finder->find(finder->doc, id, 0);
        if (!source) return out;
        std::string bytes = bytesOf(*source);
        if (!isJpeg(bytes)) return out;
        out.bytes = std::move(bytes);
        out.upright = source->oriented;
        return out;
    };
}

} // namespace bro::pdf::write
