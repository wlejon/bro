#pragma once

// The standard security handler, revisions 2 to 6: RC4 and AES, opened with
// the empty password or a given one (the user's or the owner's).

#include "pdf/read/object.h"

#include <memory>
#include <string>

namespace bro::pdf::read {

class Crypt {
public:
    enum class Method : uint8_t { None, Rc4, Aes128, Aes256 };

    /// `encrypt` is the resolved encryption dictionary and `id` the first half
    /// of the file's. Null when the password does not open it (`wrong`), or the
    /// handler is one that is not known.
    static std::unique_ptr<Crypt> open(const Dict& encrypt, const std::string& id, const std::string& password, bool& wrong);

    void string(std::string& s, Ref id) const;
    /// `filter` is the stream's own crypt filter, or empty.
    Bytes stream(const uint8_t* data, size_t size, Ref id, const std::string& filter, bool embedded) const;
    bool sealsMetadata() const { return metadata_; }
    int permissions() const { return permissions_; }

    // The other way, for writing.
    enum class What : uint8_t { String, Stream, File };
    std::string seal(std::string_view data, Ref id, What what) const;
    /// One of revision 6 (AES of 256 bits) with a key of its own; `encrypt`
    /// gets its dictionary. Null when there are no random numbers to be had.
    static std::unique_ptr<Crypt> make(const std::string& user, const std::string& owner, int permissions, Dict& encrypt);

private:
    std::string keyFor(Ref id, Method m) const;
    Bytes decrypt(const uint8_t* data, size_t size, Ref id, Method m) const;
    Method methodOf(const std::string& name) const;

    std::string key_;
    Method strings_ = Method::Rc4, streams_ = Method::Rc4, files_ = Method::Rc4;
    std::vector<std::pair<std::string, Method>> filters_;
    bool metadata_ = true;
    int permissions_ = -1;
};

} // namespace bro::pdf::read
