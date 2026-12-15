// Fuzz harness for bro's JSON reader (bro::util::parseJson) and JSON serializer
// round-trip + bro::engine::Settings ingestion from arbitrary/malformed JSON.

#include "fuzz_driver.h"

#include "engine/settings.h"
#include "util/json_in.h"
#include "util/json_out.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

void emitValue(const bro::util::JsonValue& v, bro::util::JsonOut& out, int depth = 0) {
    if (depth > 64) {
        out.null();
        return;
    }
    using T = bro::util::JsonValue::Type;
    switch (v.type) {
        case T::Null: out.null(); break;
        case T::Bool: out.boolean(v.boolean); break;
        case T::Number: out.number(v.number); break;
        case T::String: out.string(v.string); break;
        case T::Array:
            out.beginArray();
            for (const auto& e : v.array) emitValue(e, out, depth + 1);
            out.endArray();
            break;
        case T::Object:
            out.beginObject();
            for (const auto& [k, val] : v.object) {
                out.key(k);
                emitValue(val, out, depth + 1);
            }
            out.endObject();
            break;
    }
}

const std::string& tempSettingsPath() {
    static const std::string p =
        "/tmp/bro_fuzz_settings_" + std::to_string(static_cast<unsigned long>(::getpid())) + ".json";
    return p;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size == 0) return 0;
    const size_t clamped = std::min<size_t>(size, 16384);
    const std::string_view sv(reinterpret_cast<const char*>(data), clamped);

    // 1. Parse arbitrary JSON and round-trip valid trees through JsonOut -> parseJson.
    bro::util::JsonValue val;
    std::string err;
    if (bro::util::parseJson(sv, val, &err)) {
        bro::util::JsonOut out;
        emitValue(val, out);
        bro::util::JsonValue reparsed;
        (void)bro::util::parseJson(out.str(), reparsed, &err);
    }

    // 2. Periodically exercise Settings disk load against arbitrary JSON payloads.
    if ((data[0] & 7u) == 0) {
        const std::string& path = tempSettingsPath();
        {
            std::ofstream f(path, std::ios::binary | std::ios::trunc);
            f.write(sv.data(), static_cast<std::streamsize>(sv.size()));
        }
        bro::engine::Settings settings(path);
        (void)settings.current();
    }
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    const std::vector<std::string> seeds = {
        R"({"graphics":{"width":1920,"height":1080,"vsync":true,"maxFps":144},"audio":{"muted":false,"masterVolume":0.5}})",
        R"({"a":[1,2,-3.14e+99,null,true,false,"hello\u0000\uD83D\uDE00world"]})",
        R"([[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]])",
        R"({"dup":1,"dup":2,"esc":"\"\\\/\b\f\n\r\t\uD800\uDEAD"})",
        R"({"appearance":{"colorScheme":"dark"},"input":{"scrollSpeed":-1e308,"actionBindings":[{"action":"jump","keys":["Space"]}]}})",
        R"({invalid json: [1, 2,})",
    };
    const int rc = bro::fuzz::runStandalone("bro_fuzz_json_settings", argc, argv, seeds, 5000, 8192);
    std::error_code ec;
    std::filesystem::remove(tempSettingsPath(), ec);
    return rc;
}
#endif
