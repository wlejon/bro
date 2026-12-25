#pragma once

// Signing a document with a certificate and its key: PKCS #7, detached, over
// all of the file, by OpenSSL.

#include "pdf/edit/objects.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bro::pdf::edit {

struct SignOptions {
    /// A PKCS #12 file (.p12, .pfx), or certificates in PEM, the signer's among
    /// them, with the key there or in `key`.
    std::string certificate, key, password;
    std::string name, reason, location, contact;   // `name` is the certificate's where it is empty
    /// The form field to sign in: an empty one there is, or the name of a new one.
    std::string field;
    /// Where it is seen, in points from the page's top left; an empty box: nowhere.
    int page = 0;
    gfx::Rect box;
    std::string text;                              // instead of what is said about it
    std::vector<uint8_t> pixels;                   // a picture beside it, RGBA, not multiplied by alpha
    int pixelsWide = 0, pixelsHigh = 0;
    /// The first signature can say what may be done after it: 1 nothing, 2 fill
    /// in and sign, 3 annotate too. 0 for one that does not.
    int certify = 0;
    bool scrub = false;                            // something was redacted (SaveOptions)
};

/// The document as a signed file. It is an addition to the file it was read
/// from, unless there is something to be left out of that and no signature in
/// it. The document stays as it was. Throws Refused.
std::string sign(Document& doc, const SignOptions& options);

struct IdentityOptions {
    std::string name, organization, email, password;
    int days = 5 * 365;
};
/// A new key with a certificate signed by itself, as a PKCS #12 file.
std::string createIdentity(const IdentityOptions& options);

} // namespace bro::pdf::edit
