#include "render/software_cursor.h"

#include "render/drawing.h"

#include <iostream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::cerr << "  FAIL: " #cond " (line " << __LINE__ << ")" << std::endl;  \
            ++gFailures;                                                              \
        }                                                                             \
    } while (0)

uint32_t countNonZeroPixels(const bro::render::Bitmap& b) {
    uint32_t count = 0;
    for (size_t i = 3; i < b.bytes(); i += 4) count += b.data()[i] > 0;
    return count;
}

} // namespace

int main() {
    std::cout << "=== Running test_software_cursor ===" << std::endl;

    // 1. Shape "none" does not draw
    {
        bro::render::Drawing drawing(64, 64);
        bro::render::drawSoftwareCursor(drawing.canvas(), 32.0f, 32.0f, "none");
        CHECK(countNonZeroPixels(*drawing.finish()) == 0);
    }

    // 2. Arrow cursor ("default") draws visible pixels
    {
        bro::render::Drawing drawing(64, 64);
        bro::render::drawSoftwareCursor(drawing.canvas(), 32.0f, 32.0f, "default");
        uint32_t painted = countNonZeroPixels(*drawing.finish());
        CHECK(painted > 50);
        std::cout << "  'default' arrow drew " << painted << " pixels" << std::endl;
    }

    // 3. Test all standard shapes
    const std::vector<std::string> shapes = {
        "pointer", "hand", "text", "vertical-text", "xterm",
        "crosshair", "cell", "move", "ew-resize", "col-resize",
        "ns-resize", "row-resize", "not-allowed", "no-drop", "wait", "progress"
    };

    for (const auto& shape : shapes) {
        bro::render::Drawing drawing(64, 64);
        bro::render::drawSoftwareCursor(drawing.canvas(), 32.0f, 32.0f, shape, 1.0f);
        uint32_t painted = countNonZeroPixels(*drawing.finish());
        CHECK(painted > 20);
        std::cout << "  '" << shape << "' cursor drew " << painted << " pixels" << std::endl;
    }

    if (gFailures == 0) {
        std::cout << "=== test_software_cursor: ALL TESTS PASSED ===" << std::endl;
        return 0;
    } else {
        std::cerr << "=== test_software_cursor: " << gFailures << " FAILURES ===" << std::endl;
        return 1;
    }
}
