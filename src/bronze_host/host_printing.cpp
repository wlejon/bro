// A PDF on paper: its pages drawn by src/pdf/read for the system's printer.

#include "bronze_host/host_printing.h"

#include "gfx/canvas.h"
#include "gfx/cpu.h"
#include "pdf/read/document.h"
#include "pdf/read/interp.h"
#include "platform/dialogs.h"
#include "platform/printing.h"
#include "util/log.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

namespace rd = bro::pdf::read;

constexpr double kSeconds = 120;                 // for any one page
constexpr uint64_t kBytes = uint64_t{2} << 30;   // decoded by it
constexpr int kRows = 256;                       // of a page drawn at a time

bool drawPage(rd::Document& doc, int index, int width, int height, const platform::PrintJob::Band& band) {
    doc.budget.begin(kSeconds, kBytes);
    const std::vector<rd::Page>& pages = doc.pages();
    if (index < 0 || size_t(index) >= pages.size()) return false;
    const rd::Page& page = pages[size_t(index)];
    if (!(page.width() > 0) || !(page.height() > 0)) return false;

    gfx::DisplayList list;
    {
        gfx::Canvas canvas(list, width, height);
        canvas.clear({1, 1, 1, 1});
        rd::Interpreter run(doc, page, &canvas, gfx::Matrix::scale(float(width) / page.width(), float(height) / page.height()),
                            nullptr);
        run.contents();
        run.annotations();
    }
    const size_t stride = size_t(width) * 4;
    std::vector<uint8_t> pixels(stride * size_t(std::min(kRows, height)));
    for (int top = 0; top < height; top += kRows) {
        const int rows = std::min(kRows, height - top);
        std::fill(pixels.begin(), pixels.end(), uint8_t{0});
        gfx::draw(list, {pixels.data(), stride, gfx::IRect::xywh(0, top, width, rows)});
        if (!band(top, rows, pixels.data())) return false;
    }
    return true;
}

}  // namespace

bool printPdf(const std::string& bytes, const std::string& title) {
    std::string why;
    bool locked = false;
    const auto file = std::make_shared<const rd::Bytes>(bytes.begin(), bytes.end());
    // The dialog's thread has it from here on.
    const std::shared_ptr<rd::Document> doc = rd::Document::open(file, "", why, locked);
    if (!doc) {
        LOG_ERROR("print: %s", why.c_str());
        return false;
    }
    doc->budget.begin(kSeconds, kBytes);
    platform::PrintJob job;
    job.title = title;
    for (const rd::Page& page : doc->pages()) job.pages.push_back({page.width(), page.height()});
    if (job.pages.empty()) return false;
    job.draw = [doc](int index, int width, int height, const platform::PrintJob::Band& band) {
        return drawPage(*doc, index, width, height, band);
    };
    return platform::Dialogs::openPrintDialog(std::move(job));
}

}  // namespace bro::bronze_host
