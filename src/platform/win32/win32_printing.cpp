// Printing on Windows: the common print dialog on a thread of its own, owned by
// the window, and the pages sent to the chosen printer through GDI as pixels.
#include "platform/desktop_platform.h"
#include "platform/printing.h"
#include "platform/win32/win32_backend.h"
#include "util/log.h"

#include <commdlg.h>
#include <objbase.h>

#include <algorithm>
#include <cmath>
#include <thread>
#include <utility>

namespace bro::platform {

namespace {

constexpr int kFinest = 600;   // dots per inch drawn; a finer printer gets them larger

// What the dialog gives back, freed.
struct Chosen {
    PRINTDLGW dialog{};
    Chosen() { dialog.lStructSize = sizeof(PRINTDLGW); }
    ~Chosen() {
        if (dialog.hDC) DeleteDC(dialog.hDC);
        if (dialog.hDevMode) GlobalFree(dialog.hDevMode);
        if (dialog.hDevNames) GlobalFree(dialog.hDevNames);
    }
    Chosen(const Chosen&) = delete;
    Chosen& operator=(const Chosen&) = delete;
};

bool isWide(const PrintJob::Page& page) { return page.width > page.height; }

void turn(HGLOBAL devMode, bool wide) {
    if (!devMode) return;
    if (auto* mode = static_cast<DEVMODEW*>(GlobalLock(devMode))) {
        mode->dmFields |= DM_ORIENTATION;
        mode->dmOrientation = wide ? DMORIENT_LANDSCAPE : DMORIENT_PORTRAIT;
        GlobalUnlock(devMode);
    }
}

bool printPage(HDC dc, const PrintJob& job, int index) {
    const PrintJob::Page& page = job.pages[static_cast<size_t>(index)];
    const int dotsX = GetDeviceCaps(dc, LOGPIXELSX), dotsY = GetDeviceCaps(dc, LOGPIXELSY);
    const int paperW = GetDeviceCaps(dc, PHYSICALWIDTH), paperH = GetDeviceCaps(dc, PHYSICALHEIGHT);
    if (dotsX <= 0 || dotsY <= 0 || !(page.width > 0) || !(page.height > 0)) return false;

    // As large as it is, in the middle of the paper; smaller where that is.
    double wide = double(page.width) / 72 * dotsX, high = double(page.height) / 72 * dotsY;
    if (paperW > 0 && paperH > 0) {
        const double fit = std::min(paperW / wide, paperH / high);
        if (fit < 0.995) wide *= fit, high *= fit;
    }
    const int left = paperW > 0 ? int(std::lround((paperW - wide) / 2)) - GetDeviceCaps(dc, PHYSICALOFFSETX) : 0;
    const int top = paperH > 0 ? int(std::lround((paperH - high) / 2)) - GetDeviceCaps(dc, PHYSICALOFFSETY) : 0;

    const double shrinkX = std::min(1.0, double(kFinest) / dotsX), shrinkY = std::min(1.0, double(kFinest) / dotsY);
    const int width = std::max(1, int(std::lround(wide * shrinkX))), height = std::max(1, int(std::lround(high * shrinkY)));
    const auto down = [&](int row) { return top + int(std::lround(high * row / height)); };

    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, nullptr);
    std::vector<uint8_t> bgr;
    return job.draw(index, width, height, [&](int from, int rows, const uint8_t* rgba) {
        const size_t bytes = size_t(width) * size_t(rows) * 4;
        bgr.assign(rgba, rgba + bytes);
        for (size_t i = 0; i < bytes; i += 4) std::swap(bgr[i], bgr[i + 2]);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -rows;   // from the top down
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        return StretchDIBits(dc, left, down(from), int(std::lround(wide)), down(from + rows) - down(from), 0, 0, width, rows,
                             bgr.data(), &info, DIB_RGB_COLORS, SRCCOPY) != int(GDI_ERROR);
    });
}

void run(HWND owner, const PrintJob& job) {
    Chosen chosen;
    PRINTDLGW& d = chosen.dialog;
    // The default printer's settings, turned as the first page is.
    d.Flags = PD_RETURNDEFAULT;
    if (PrintDlgW(&d)) turn(d.hDevMode, isWide(job.pages.front()));

    const WORD count = WORD(std::min<size_t>(job.pages.size(), 0xFFFF));
    d.hwndOwner = owner;
    d.Flags = PD_ALLPAGES | PD_NOSELECTION | PD_RETURNDC | PD_USEDEVMODECOPIESANDCOLLATE;
    d.nFromPage = d.nMinPage = 1;
    d.nToPage = d.nMaxPage = count;
    d.nCopies = 1;
    if (!PrintDlgW(&d)) {
        if (const DWORD why = CommDlgExtendedError()) LOG_ERROR("print: the dialog failed (0x%04lx)", why);
        return;
    }
    if (!d.hDC) {
        LOG_ERROR("print: the printer cannot be drawn on");
        return;
    }
    int first = 0, last = int(job.pages.size()) - 1;
    if (d.Flags & PD_PAGENUMS) {
        first = std::clamp(int(d.nFromPage) - 1, 0, last);
        last = std::clamp(int(d.nToPage) - 1, first, last);
    }

    const std::wstring title = desktop::utf8ToWide(job.title);
    DOCINFOW doc{};
    doc.cbSize = sizeof(doc);
    doc.lpszDocName = title.c_str();
    if (StartDocW(d.hDC, &doc) <= 0) {   // given up where a file's name was asked for, too
        if (const DWORD why = GetLastError(); why != ERROR_CANCELLED && why != ERROR_SUCCESS)
            LOG_ERROR("print: the printer took no document (%lu)", why);
        return;
    }
    // The way the paper lies as the user left it; a page unlike the first is
    // turned from that.
    bool turned = false;
    for (int i = first; i <= last; ++i) {
        const bool other = isWide(job.pages[size_t(i)]) != isWide(job.pages[size_t(first)]);
        if (other != turned && d.hDevMode) {
            if (auto* mode = static_cast<DEVMODEW*>(GlobalLock(d.hDevMode))) {
                mode->dmFields |= DM_ORIENTATION;
                mode->dmOrientation = mode->dmOrientation == DMORIENT_LANDSCAPE ? DMORIENT_PORTRAIT : DMORIENT_LANDSCAPE;
                ResetDCW(d.hDC, mode);
                GlobalUnlock(d.hDevMode);
            }
            turned = other;
        }
        if (StartPage(d.hDC) <= 0 || !printPage(d.hDC, job, i) || EndPage(d.hDC) <= 0) {
            LOG_ERROR("print: page %d could not be printed", i + 1);
            AbortDoc(d.hDC);
            return;
        }
    }
    EndDoc(d.hDC);
}

} // namespace

bool openPrintDialog(Window* parent, PrintJob job) {
    // (Where every window is kept hidden, nobody is there to answer.)
    if (job.pages.empty() || !job.draw || win32::keepHidden()) return false;
    win32::setupProcess();
    // An owner that is never shown would leave the dialog behind everything.
    HWND owner = desktop::hwndOf(parent);
    if (owner && !IsWindowVisible(owner)) owner = nullptr;
    std::thread([owner, job = std::move(job)] {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        run(owner, job);
        if (SUCCEEDED(com)) CoUninitialize();
    }).detach();
    return true;
}

} // namespace bro::platform
