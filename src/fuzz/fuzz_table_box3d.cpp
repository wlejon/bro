// Fuzz harness for brotable binary/text parsers (Parquet, Arrow IPC, .brotable,
// CSV) and box3d binary replay / heightfield loaders.

#include "fuzz_driver.h"

#include <box3d/box3d.h>
#include <brotable/table_arrow_ipc.h>
#include <brotable/table_ingest_csv.h>
#include <brotable/table_ingest_parquet.h>
#include <brotable/table_io.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <process.h>
#define BRO_FUZZ_PID() _getpid()
#else
#include <unistd.h>
#define BRO_FUZZ_PID() getpid()
#endif

namespace {

struct ScratchTable {
    std::filesystem::path dir;
    std::filesystem::path path;
    ScratchTable() {
        std::error_code ec;
        dir = std::filesystem::temp_directory_path(ec) /
              ("bro_fuzz_tbl_" + std::to_string(static_cast<long long>(BRO_FUZZ_PID())));
        std::filesystem::create_directories(dir, ec);
        path = dir / "input.bin";
    }
    ~ScratchTable() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    bool write(const uint8_t* data, size_t n) const {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        if (n > 0) f.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(n));
        return static_cast<bool>(f);
    }
};

ScratchTable& scratch() {
    static ScratchTable s;
    return s;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size < 2) return 0;
    const uint8_t selector = data[0] % 6u;
    const uint8_t* payload = data + 1;
    const size_t n = std::min<size_t>(size - 1, 32768);

    std::string err;
    switch (selector) {
        case 0:
            (void)brotable::ingestParquetFromMemory(payload, n, {}, &err);
            break;
        case 1:
            (void)brotable::ingestCsvFromMemory(reinterpret_cast<const char*>(payload), n, {}, &err);
            break;
        case 2:
            if (scratch().write(payload, n)) {
                (void)brotable::loadArrowIpcFile(scratch().path.string(), &err);
            }
            break;
        case 3:
            if (scratch().write(payload, n)) {
                (void)brotable::loadTableFromFile(scratch().path.string(), &err);
            }
            break;
        case 4: {
            b3RecPlayer* player = b3CreatePlayer(payload, static_cast<int>(n), 1);
            if (player) {
                (void)b3RecPlayer_StepFrame(player);
                b3DestroyPlayer(player);
            }
            break;
        }
        case 5: {
            if (n >= 20) {
                b3HeightFieldDef def{};
                int32_t cx = 0, cz = 0;
                float sx = 1.0f, sz = 1.0f;
                std::memcpy(&cx, payload, 4);
                std::memcpy(&cz, payload + 4, 4);
                std::memcpy(&sx, payload + 8, 4);
                std::memcpy(&sz, payload + 12, 4);
                def.countX = cx;
                def.countZ = cz;
                def.scale = {sx, 1.0f, sz};
                const size_t rem = (n - 16) / sizeof(float);
                std::vector<float> heights(rem);
                if (rem > 0) std::memcpy(heights.data(), payload + 16, rem * sizeof(float));
                if (cx > 0 && cz > 0 && static_cast<uint64_t>(cx) * static_cast<uint64_t>(cz) <= rem) {
                    def.heights = heights.data();
                    b3HeightFieldData* hf = b3CreateHeightField(&def);
                    if (hf) b3DestroyHeightField(hf);
                }
            }
            break;
        }
    }
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    const std::vector<std::string> seeds = {
        std::string("\x00PAR1\x00\x00\x00\x00PAR1", 13),
        std::string("\x01", 1) + "a,b,c\n1,hello,3.5\n2,\"quoted,val\",-4\n",
        std::string("\x02ARROW1\x00\x00\x00\x00\x00\x00ARROW1", 19),
        std::string("\x03BROT\x04\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 17),
        std::string("\x04B3RC\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 17),
        std::string("\x05\x02\x00\x00\x00\x02\x00\x00\x00\x00\x00\x80\x3f\x00\x00\x80\x3f\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 33),
    };
    return bro::fuzz::runStandalone("bro_fuzz_table_box3d", argc, argv, seeds, 4000, 16384);
}
#endif
