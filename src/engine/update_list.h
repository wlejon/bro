#pragma once

// What a published version consists of, signed (docs/apps.md, "Updates").
// <url>/update.json is { "list": "<JSON text>", "signature": "<base64>" }: one
// file, so a list and its signature are never of two versions. The signature
// is ECDSA P-256 with SHA-256 over the text's bytes, and the text is
//
//   { "format": 1, "app": "fresh-eyes", "number": 1766800000, "version": "1.2",
//     "files": [ { "path": "libbro.dll", "size": 1, "sha256": "<hex>",
//                  "packed": { "size": 1, "sha256": "<hex>" } }, ... ] }
//
// Each file is at <url>/files/<sha256>.z, zlib-packed. Nothing in a list is
// looked at before its signature is good, and one for another app is refused.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace bro::engine {

struct UpdateFile {
    std::string path;  // relative, forward slashes
    uint64_t size = 0;
    std::string sha256;
    uint64_t packedSize = 0;
    std::string packedSha256;
};

struct UpdateList {
    std::string app;
    uint64_t number = 0;
    std::string version;  // for people
    std::vector<UpdateFile> files;
};

/// Where an app's updates come from: bro.json's `update`.
struct UpdateSource {
    std::string app;
    std::string url;  // ends in '/'
    std::string key;  // the public key: base64 of its SubjectPublicKeyInfo
};

/// Whether the source can be used, its address given the '/' at its end. False with why.
bool checkUpdateSource(UpdateSource& source, std::string& error);

/// The source a bundle's bro.json names, or its default app's. False when
/// neither does, or it is not usable (`error` says why; empty for none).
bool readUpdateSource(const std::filesystem::path& bundle, UpdateSource& out, std::string& error);

/// A relative path that stays in its folder and is a plain file name on every
/// system in each part.
bool isSafeUpdatePath(const std::string& path);

/// Checks the signature and then the list. False with why.
bool openUpdateList(const std::string& text, const UpdateSource& source, UpdateList& out, std::string& error);

/// Every file below `dir`, hashed; `started` left out. False with why.
bool listUpdateFiles(const std::filesystem::path& dir, UpdateList& out, std::string& error);

/// The signed file's text; `privateKey` is base64 PKCS#8. "" with why.
std::string sealUpdateList(const UpdateList& list, const std::string& privateKey, std::string& error);

/// A new key pair, base64.
bool makeUpdateKey(std::string& privateKey, std::string& publicKey);
/// The public half of a private key, "" when it is none.
std::string publicUpdateKey(const std::string& privateKey);

std::string hashFile(const std::filesystem::path& path, uint64_t* size = nullptr);
bool packFile(const std::filesystem::path& from, const std::filesystem::path& to);
/// Unpacks into `to` and checks size and hash; removes `to` when they differ.
bool unpackFile(const std::filesystem::path& from, const std::filesystem::path& to, const UpdateFile& expected,
                const std::function<bool()>& stopped, std::string& error);

}  // namespace bro::engine
