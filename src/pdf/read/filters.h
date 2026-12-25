#pragma once

// Stream filters. Each takes what it can of damaged data and gives what it got
// out of it, never more than `cap` bytes.

#include "pdf/read/object.h"

#include <chrono>

namespace bro::pdf::read {

/// How much work one call may do. Shared by everything done for it, and asked
/// wherever a file could make the work grow.
class Budget {
public:
    void begin(double seconds, uint64_t bytes) {
        until_ = std::chrono::steady_clock::now() + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                                        std::chrono::duration<double>(seconds));
        bytes_ = bytes;
        out_ = false;
    }
    /// Time is up, or the bytes are.
    bool spent() {
        if (!out_ && std::chrono::steady_clock::now() > until_) out_ = true;
        return out_;
    }
    /// Bytes decoded.
    void take(uint64_t n) {
        if (n > bytes_) out_ = true;
        bytes_ -= n > bytes_ ? bytes_ : n;
    }
    uint64_t left() const { return bytes_; }

private:
    std::chrono::steady_clock::time_point until_ = std::chrono::steady_clock::time_point::max();
    uint64_t bytes_ = uint64_t{1} << 30;
    bool out_ = false;
};

/// Deflate within zlib's wrapping, or bare. False when it broke off early.
bool inflate(const uint8_t* data, size_t size, size_t cap, Bytes& out);
void lzwDecode(const uint8_t* data, size_t size, bool early, size_t cap, Bytes& out);
void ascii85Decode(const uint8_t* data, size_t size, size_t cap, Bytes& out);
void asciiHexDecode(const uint8_t* data, size_t size, size_t cap, Bytes& out);
void runLengthDecode(const uint8_t* data, size_t size, size_t cap, Bytes& out);
/// PNG's and TIFF's predictors, undone in place.
void unpredict(Bytes& data, int predictor, int colors, int bits, int columns);

struct FaxParams {
    int k = 0;               // < 0: Group 4; 0: Group 3 in one dimension; > 0: mixed
    int columns = 1728;
    int rows = 0;            // 0: until the data ends
    bool byteAlign = false;
    bool blackIs1 = false;
    bool endOfLine = false;
    bool endOfBlock = true;
};
/// One bit to a pixel, rows padded to bytes. `used`, when given, gets the bytes read.
void faxDecode(const uint8_t* data, size_t size, const FaxParams& p, size_t cap, Bytes& out, size_t* used = nullptr);

/// The one page of an embedded JBIG2 stream, one bit to a pixel, 1 black.
/// `why` gets what could not be read of it.
bool jbig2Decode(const uint8_t* data, size_t size, const Bytes& globals, int width, int height, Budget& budget, Bytes& out,
                 std::string& why);

} // namespace bro::pdf::read
