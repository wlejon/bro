// Fuzz harness for WebAssembly as bronze reads it: a module's bytes, decoded
// and validated, printed as text and assembled again; and the text format.
// Text begins with an open bracket, bytes with "\0asm".

#include "fuzz_driver.h"

#include "wasm/module.h"
#include "wasm/text/wat.h"

#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

using namespace bronze::wasm;

namespace {

void module(const std::vector<uint8_t>& bytes) {
    CompileError error;
    const auto m = decodeModule(bytes, error);
    const bool valid = validateModule(bytes);
    if (valid != (m != nullptr)) std::abort();   // the two ways of asking agree
    if (!m) {
        (void)error.format();
        return;
    }
    FunctionBody body;
    for (uint32_t f = m->importedFunctions; f < m->functions.size(); ++f)
        if (!decodeFunction(*m, f, body, error)) std::abort();
    std::string text;
    try {
        text = wat::disassemble(bytes);
        (void)wat::assemble(text);
    } catch (const std::exception&) {   // what the text format cannot say
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size == 0 || size > (1 << 16)) return 0;
    if (data[0] == 0) {
        module({data, data + size});
        return 0;
    }
    std::vector<uint8_t> bytes;
    try {
        bytes = wat::assemble({reinterpret_cast<const char*>(data), size});
    } catch (const std::exception&) {
        return 0;
    }
    module(bytes);
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    using bro::fuzz::lit;
    const std::vector<std::string> seeds = {
        lit("\x00" "asm\x01\x00\x00\x00\x01\x07\x01\x60\x02\x7f\x7f\x01\x7f\x03\x02\x01\x00\x07\x07\x01\x03" "add\x00\x00\x0a\x09\x01\x07\x00\x20\x00\x20\x01\x6a\x0b"),
        "(module (memory 1) (data (i32.const 0) \"hi\") (func (export \"f\") (param i32) (result i32) (block (br_if 0 (local.get 0))) (i32.load (i32.const 0))))",
        "(module (type $s (struct (field (mut i32)))) (table 2 funcref) (elem (i32.const 0) $g) (func $g (result (ref null $s)) (struct.new $s (i32.const 1))))",
    };
    return bro::fuzz::runStandalone("bro_fuzz_wasm", argc, argv, seeds, 5000, 2048);
}
#endif
