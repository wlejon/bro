#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#ifndef BRO_FUZZ_LIBFUZZER
namespace bro::fuzz {

template <size_t N>
inline std::string lit(const char (&s)[N]) {
    return std::string(s, N - 1);
}

inline uint64_t nextRand(uint64_t& state) {
    state ^= state >> 12;
    state ^= state << 25;
    state ^= state >> 27;
    return state * 0x2545F4914F6CDD1DULL;
}

inline std::vector<uint8_t> mutateInput(const std::vector<std::vector<uint8_t>>& corpus,
                                        uint64_t& rng, size_t maxBytes) {
    std::vector<uint8_t> buf;
    if (!corpus.empty() && (nextRand(rng) & 7u) != 0) {
        buf = corpus[nextRand(rng) % corpus.size()];
    } else {
        const size_t n = static_cast<size_t>(nextRand(rng) % 256u);
        buf.resize(n);
        for (size_t i = 0; i < n; ++i) buf[i] = static_cast<uint8_t>(nextRand(rng) & 0xFFu);
    }

    const int ops = 1 + static_cast<int>(nextRand(rng) % 5u);
    for (int op = 0; op < ops; ++op) {
        const uint64_t r = nextRand(rng);
        switch (r % 6u) {
            case 0:  // flip a bit
                if (!buf.empty()) {
                    const size_t idx = static_cast<size_t>(nextRand(rng) % buf.size());
                    buf[idx] ^= static_cast<uint8_t>(1u << (nextRand(rng) & 7u));
                }
                break;
            case 1:  // overwrite a byte (including interesting delimiters/nulls/high bytes)
                if (!buf.empty()) {
                    static constexpr uint8_t kInteresting[] = {
                        0x00, 0x09, 0x0A, 0x0D, 0x1B, 0x20, 0x22, 0x27, 0x2F, 0x3A,
                        0x3B, 0x3C, 0x3E, 0x5B, 0x5C, 0x5D, 0x7B, 0x7D, 0x7F, 0xFF};
                    const size_t idx = static_cast<size_t>(nextRand(rng) % buf.size());
                    buf[idx] = (nextRand(rng) & 1u)
                                   ? kInteresting[nextRand(rng) % sizeof(kInteresting)]
                                   : static_cast<uint8_t>(nextRand(rng) & 0xFFu);
                }
                break;
            case 2:  // insert random bytes
                if (buf.size() < maxBytes) {
                    const size_t pos = buf.empty() ? 0 : static_cast<size_t>(nextRand(rng) % (buf.size() + 1));
                    const size_t count = 1 + static_cast<size_t>(nextRand(rng) % 16u);
                    const size_t add = (buf.size() + count > maxBytes) ? (maxBytes - buf.size()) : count;
                    buf.insert(buf.begin() + static_cast<std::ptrdiff_t>(pos), add,
                               static_cast<uint8_t>(nextRand(rng) & 0xFFu));
                }
                break;
            case 3:  // delete a slice
                if (!buf.empty()) {
                    const size_t pos = static_cast<size_t>(nextRand(rng) % buf.size());
                    const size_t del = 1 + static_cast<size_t>(nextRand(rng) % (buf.size() - pos));
                    buf.erase(buf.begin() + static_cast<std::ptrdiff_t>(pos),
                              buf.begin() + static_cast<std::ptrdiff_t>(pos + del));
                }
                break;
            case 4:  // splice from another seed
                if (!corpus.empty() && buf.size() < maxBytes) {
                    const auto& other = corpus[nextRand(rng) % corpus.size()];
                    if (!other.empty()) {
                        const size_t from = static_cast<size_t>(nextRand(rng) % other.size());
                        size_t len = 1 + static_cast<size_t>(nextRand(rng) % (other.size() - from));
                        if (buf.size() + len > maxBytes) len = maxBytes - buf.size();
                        const size_t pos = buf.empty() ? 0 : static_cast<size_t>(nextRand(rng) % (buf.size() + 1));
                        buf.insert(buf.begin() + static_cast<std::ptrdiff_t>(pos),
                                   other.begin() + static_cast<std::ptrdiff_t>(from),
                                   other.begin() + static_cast<std::ptrdiff_t>(from + len));
                    }
                }
                break;
            case 5:  // duplicate / repeat a chunk (stresses nesting & bounds)
                if (!buf.empty() && buf.size() < maxBytes) {
                    const size_t pos = static_cast<size_t>(nextRand(rng) % buf.size());
                    size_t len = 1 + static_cast<size_t>(nextRand(rng) % std::min<size_t>(buf.size() - pos, 32));
                    const size_t reps = 2 + static_cast<size_t>(nextRand(rng) % 8u);
                    std::vector<uint8_t> chunk(buf.begin() + static_cast<std::ptrdiff_t>(pos),
                                               buf.begin() + static_cast<std::ptrdiff_t>(pos + len));
                    for (size_t k = 0; k < reps && buf.size() + chunk.size() <= maxBytes; ++k) {
                        buf.insert(buf.end(), chunk.begin(), chunk.end());
                    }
                }
                break;
        }
    }
    return buf;
}

inline int runStandalone(const char* name, int argc, char** argv,
                         const std::vector<std::string>& builtinSeeds,
                         size_t defaultIterations = 2000,
                         size_t maxBytes = 8192) {
    size_t iterations = defaultIterations;
    uint64_t seed = 0x5EEDBEEF12345678ULL;
    std::vector<std::vector<uint8_t>> corpus;
    corpus.reserve(builtinSeeds.size());
    for (const auto& s : builtinSeeds) {
        corpus.emplace_back(s.begin(), s.end());
    }

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg.rfind("--iterations=", 0) == 0) {
            iterations = static_cast<size_t>(std::strtoull(arg.c_str() + 13, nullptr, 10));
        } else if (arg.rfind("--seed=", 0) == 0) {
            seed = std::strtoull(arg.c_str() + 7, nullptr, 0);
        } else if (std::filesystem::is_regular_file(arg)) {
            std::ifstream in(arg, std::ios::binary);
            std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
            corpus.push_back(std::move(bytes));
        }
    }

    // 1. Run every seed verbatim (including empty input).
    LLVMFuzzerTestOneInput(nullptr, 0);
    for (const auto& s : corpus) {
        LLVMFuzzerTestOneInput(s.empty() ? nullptr : s.data(), s.size());
    }

    // 2. Run deterministic mutations.
    uint64_t rng = seed ? seed : 1ULL;
    for (size_t i = 0; i < iterations; ++i) {
        auto mutated = mutateInput(corpus, rng, maxBytes);
        LLVMFuzzerTestOneInput(mutated.empty() ? nullptr : mutated.data(), mutated.size());
    }

    std::printf("%s: OK (%zu seeds + %zu mutations, seed=0x%llx)\n",
                name, corpus.size(), iterations, static_cast<unsigned long long>(seed));
    return 0;
}

}  // namespace bro::fuzz
#endif
