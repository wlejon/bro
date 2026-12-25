// Fuzz harness for the files bro.cad reads: STEP, whose solids are meshed and
// written again, and DXF. The first byte says which.

#include "fuzz_driver.h"

#include "cad/body.h"
#include "cad/files.h"

#include <string>
#include <vector>

using namespace bro::cad;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size < 2 || size > (1 << 18)) return 0;
    const std::string text(reinterpret_cast<const char*>(data) + 1, size - 1);
    try {
        if (data[0] & 1) {
            const DxfRead r = readDxf(text, 1e-3);
            (void)writeDxf(r.sheets, 0.1);
            return 0;
        }
        const StepRead r = readStep(text);
        std::vector<StepPart> parts;
        for (const StepRead::Part& p : r.parts) {
            (void)skin(p.body, 0.5);
            parts.push_back({p.name, &p.body});
        }
        (void)writeStep(parts, false);
    } catch (const std::exception&) {   // a refusal
    }
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    const std::vector<std::string> seeds = {
        "\x01  0\nSECTION\n  2\nENTITIES\n  0\nLINE\n  8\nA\n 10\n0\n 20\n0\n 11\n10\n 21\n0\n  0\nARC\n  8\nA\n 10\n5\n 20\n0\n 40\n5\n 50\n0\n 51\n180\n"
        "  0\nCIRCLE\n  8\nB\n 10\n1\n 20\n2\n 40\n3\n  0\nENDSEC\n  0\nEOF\n",
        "\x02ISO-10303-21;\nHEADER;\nFILE_SCHEMA(('AUTOMOTIVE_DESIGN'));\nENDSEC;\nDATA;\n#1=CARTESIAN_POINT('',(0.,0.,0.));\n"
        "#2=DIRECTION('',(0.,0.,1.));\n#3=AXIS2_PLACEMENT_3D('',#1,#2,$);\n#4=PLANE('',#3);\n#5=ADVANCED_FACE('',(),#4,.T.);\n"
        "#6=CLOSED_SHELL('',(#5));\n#7=MANIFOLD_SOLID_BREP('',#6);\nENDSEC;\nEND-ISO-10303-21;\n",
    };
    return bro::fuzz::runStandalone("bro_fuzz_cad", argc, argv, seeds, 3000, 8192);
}
#endif
