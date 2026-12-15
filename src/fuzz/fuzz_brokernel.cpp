// Fuzz harness for brokernel's .bk compiler frontend, semantic analyzer,
// MIR lowering, GPU optimizer, and SPIR-V emitter.

#include "fuzz_driver.h"

#include <brokernel/brokernel.h>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace {

brokernel::Compiler& fuzzCompiler() {
    static brokernel::Compiler compiler;
    compiler.set_use_compile_cache(false);
    return compiler;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size == 0) return 0;
    const size_t clamped = std::min<size_t>(size, 4096);
    const std::string_view src(reinterpret_cast<const char*>(data), clamped);

    brokernel::CompileOptions opts;
    opts.emit_spirv = true;
    opts.compile_cpu = false;
    opts.optimize_gpu_mir = true;
    opts.opt_level = 1;
    (void)fuzzCompiler().compile_source(src, "fuzz.bk", opts);
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    const std::vector<std::string> seeds = {
        "@kernel @grid(1)\nfn add(a: read_store<f32, 1>, b: rw_store<f32, 1>, g: grid<1>) {\n"
        "  let i = g.x;\n  b[i] = a[i] + 1.0;\n}\n",
        "struct Pair { x: f32, y: f32 }\n@kernel @grid(2)\n"
        "fn fill(out: write_store<f32, 2>, k: f32, g: grid<2>) {\n"
        "  var s: f32 = 0.0;\n  for (var i: i32 = 0; i < 4; i = i + 1) { s = s + k; }\n"
        "  out[g.x, g.y] = s;\n}\n",
        "@vertex\nfn vmain(@location(0) pos: vec3<f32>) -> @builtin(position) vec4<f32> {\n"
        "  return vec4<f32>(pos.x, pos.y, pos.z, 1.0);\n}\n"
        "@fragment\nfn fmain() -> @location(0) vec4<f32> {\n"
        "  return vec4<f32>(1.0, 0.5, 0.0, 1.0);\n}\n",
        "@knob(0.5) const gain: f32 = 0.5;\n"
        "@kernel @grid(1)\nfn reduce(buf: rw_store<f32, 1>, g: grid<1>) {\n"
        "  let v = clamp(buf[g.x] * gain, 0.0, 1.0);\n"
        "  buf[g.x] = sqrt(v);\n}\n",
    };
    return bro::fuzz::runStandalone("bro_fuzz_brokernel", argc, argv, seeds, 1500, 4096);
}
#endif
