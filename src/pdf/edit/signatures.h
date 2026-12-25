#pragma once

// What the signatures of a document say, and whether the bytes they were made
// over are still those. Whether a signer is who they say they are is for the
// reader to judge: no authority is asked.

#include "pdf/edit/objects.h"

#include <string>
#include <vector>

namespace bro::pdf::edit {

struct Signature {
    std::string field;                       // its full name
    std::string kind;                        // "approval", "certification" or "timestamp"
    std::string name, reason, location, contact;
    std::string date;                        // as the document says, ISO 8601
    std::string signer, issuer, serial;      // of the certificate
    std::string validFrom, validTo;          // ISO 8601
    std::string signedAt, digest;            // as the signature itself says; the digest's algorithm
    bool intact = false;                     // the signature is over these bytes, and by this certificate
    bool wholeFile = false;                  // over the file to its end: nothing was added since
    int64_t covered = 0;                     // bytes from the start to the end of what it is over
    std::string problem;                     // why it is not intact
    int allows = 0;                          // of a certification: 1 no change, 2 filling in and signing, 3 annotating too
    // Of a time stamp within it, by another party.
    std::string stampedAt, stampedBy;
    bool stampIntact = false;                // it is over this signature
};

/// Of the file as it was opened.
std::vector<Signature> signatures(Document& doc);

/// Something the file says otherwise than an earlier state of it.
struct Change {
    std::string what;                        // "page", "annotation", "field", "signature" or "document"
    std::string how;                         // "added", "removed" or "changed"
    int page = -1;                           // from 0; in the earlier state when it was removed
    std::string name;                        // a field's, an annotation's type, or the entry of the catalog
};
/// What was added to the file behind its first `end` bytes did.
std::vector<Change> changesSince(Document& doc, size_t end);

} // namespace bro::pdf::edit
