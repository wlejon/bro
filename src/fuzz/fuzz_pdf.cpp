// Fuzz harness for bro.pdf's reading: the file and its objects, its streams
// through their filters, the pages drawn, and their text laid out.

#include "fuzz_driver.h"

#include "gfx/cpu.h"
#include "pdf/read/document.h"
#include "pdf/read/interp.h"
#include "pdf/read/text.h"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

using namespace bro::pdf::read;
namespace gfx = bro::gfx;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size == 0 || size > (1 << 20)) return 0;
    std::string why;
    bool locked = false;
    const auto doc = Document::open(std::make_shared<const Bytes>(data, data + size), "", why, locked);
    if (!doc) return 0;
    doc->budget.begin(3, 32 << 20);
    const size_t pages = std::min<size_t>(doc->pages().size(), 2);
    for (size_t i = 0; i < pages; ++i) {
        const Page page = doc->pages()[i];
        constexpr int kSide = 96;
        const float longer = std::max(page.width(), page.height());
        const float scale = longer > 0 ? kSide / longer : 1;
        std::vector<uint8_t> pixels(size_t{kSide} * kSide * 4, 255);
        gfx::DisplayList list;
        gfx::Canvas canvas(list, kSide, kSide);
        Collected seen;
        Interpreter run(*doc, page, &canvas, gfx::Matrix::scale(scale, scale), &seen);
        run.contents();
        run.annotations();
        gfx::draw(list, {pixels.data(), size_t{kSide} * 4, gfx::IRect::xywh(0, 0, kSide, kSide)});
        const PageText text = layOut(std::move(seen), doc->budget);
        (void)search(text, "a", false, false, 10);
    }
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    const auto file = [](const std::string& extra, const std::string& contents) {
        return "%PDF-1.7\n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n"
               "2 0 obj<</Type/Pages/Kids[3 0 R]/Count 1>>endobj\n"
               "3 0 obj<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 200]/Contents 4 0 R/Resources<<" + extra + ">>>>endobj\n"
               "4 0 obj<</Length " + std::to_string(contents.size()) + ">>stream\n" + contents + "\nendstream endobj\n"
               "trailer<</Root 1 0 R/Size 5>>\n%%EOF";
    };
    const std::vector<std::string> seeds = {
        file("/Font<</F<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>>>", "BT /F 24 Tf 20 100 Td (Hello) Tj T* [(a) -200 (b)] TJ ET"),
        file("", "q 1 0 0 RG 4 w [6 3] 0 d 10 10 m 90 90 l 40 20 60 80 90 10 c S 0 1 0 rg 20 20 50 60 re W f* Q"),
        file("/Shading<</S<</ShadingType 2/ColorSpace/DeviceRGB/Coords[0 0 200 200]/Function<</FunctionType 2/Domain[0 1]/C0[1 0 0]/C1[0 0 1]/N 1>>>>>>",
             "/S sh BI /W 2 /H 2 /CS /G /BPC 8 ID abcd EI"),
    };
    return bro::fuzz::runStandalone("bro_fuzz_pdf", argc, argv, seeds, 1500, 8192);
}
#endif
