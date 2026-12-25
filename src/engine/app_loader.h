#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include <utility>

namespace bro::util { class AssetMounts; }

namespace bro::engine {

struct ScriptEntry {
    std::string path;    // non-empty for <script src="...">
    std::string code;    // non-empty for inline <script>...</script>
    bool isModule = false; // <script type="module"> — evaluated as an ES module
    uint32_t line = 1;     // an inline script's: where its text starts in the page
    bool isInline() const { return path.empty(); }
};

struct AppManifest {
    std::string htmlPath;
    std::string basePath;
    std::vector<ScriptEntry> scripts;    // in document order (external + inline)
    std::vector<std::string> stylePaths;
    // <script type="importmap">: specifier key -> the path it maps to
    // (dom::Document::importMap).
    std::vector<std::pair<std::string, std::string>> importMap;
};

class AppLoader {
public:
    /// Read the entire contents of a file into a string: a path, an http(s)
    /// URL, or a blob: or data: URL's bytes.
    static std::string loadFile(const std::string& path);
    /// The same read, telling a failure (missing, refused, unreachable)
    /// from an empty file: nullopt, with the reason logged.
    static std::optional<std::string> readFile(const std::string& path);

    /// Whether a `<script type>` (lowercased, trimmed; "" for none) is a
    /// classic script: JavaScript, not a module or a data block. The
    /// page's classic scripts are the manifest's non-module ones, in
    /// document order (document.currentScript counts them).
    static bool isClassicScriptType(const std::string& type);

    /// Resolve a path against a base directory and asset mounts.
    /// Resolution order: absolute disk path > engine-supplied mount (`/lib`,
    /// `/system`, ...) > base + relative. `mounts` may be null.
    static std::string resolvePath(const std::string& base,
                                   const std::string& path,
                                   const util::AssetMounts* mounts = nullptr);

    /// The folder a file's own relative URLs resolve against. Empty for a
    /// blob: or data: URL, which lies in none.
    static std::string folderOf(const std::string& path);

    /// What a page given as text loads: its scripts, stylesheets and import
    /// map, resolved against `basePath` (or its <base href>). `xml` for an
    /// XHTML or SVG page. It has no htmlPath.
    static AppManifest pageManifest(const std::string& html, const std::string& basePath, bool xml,
                                    const util::AssetMounts* mounts = nullptr);

    /// Load an application from a directory.
    /// Looks for index.html, extracts stylesheet and script references.
    /// `mounts`, when supplied, is consulted for `/<prefix>/...` paths.
    static AppManifest loadApp(const std::string& appDir,
                               const util::AssetMounts* mounts = nullptr);
};

} // namespace bro::engine
