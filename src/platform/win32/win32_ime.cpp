// Text entry on Windows: characters (WM_CHAR, after the layout and its dead
// keys) and IME composition through IMM32. The composition is the page's to
// draw, in the text it edits; the candidate list is the IME's own window,
// placed beside that text. Outside text entry the window has no IME at all,
// so a game's keys are never composed.
#include "platform/desktop_platform.h"
#include "platform/win32/win32_window.h"

#include <imm.h>

namespace bro::platform {

namespace {

using Kind = win32::Event::Kind;

std::wstring compositionString(HIMC imc, DWORD which) {
    const LONG bytes = ImmGetCompositionStringW(imc, which, nullptr, 0);
    if (bytes <= 0) return {};
    std::wstring s(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
    ImmGetCompositionStringW(imc, which, s.data(), static_cast<DWORD>(bytes));
    return s;
}

// How many characters (code points) the first `units` UTF-16 units are.
int32_t characters(const std::wstring& s, size_t units) {
    int32_t n = 0;
    for (size_t i = 0; i < units && i < s.size(); ++i)
        if (!IS_LOW_SURROGATE(s[i])) ++n;
    return n;
}

struct Context {
    HWND hwnd;
    HIMC imc;
    explicit Context(HWND h) : hwnd(h), imc(ImmGetContext(h)) {}
    ~Context() { if (imc) ImmReleaseContext(hwnd, imc); }
};

}  // namespace

void Win32Window::start() {
    if (m_textOn) return;
    m_textOn = true;
    m_highSurrogate = 0;
    ImmAssociateContextEx(m_hwnd, nullptr, IACE_DEFAULT);
    placeIme();
}

void Win32Window::stop() {
    if (!m_textOn) return;
    if (m_composing) {
        Context c(m_hwnd);
        if (c.imc) ImmNotifyIME(c.imc, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
    }
    m_textOn = false;
    m_composing = false;
    ImmAssociateContextEx(m_hwnd, nullptr, 0);
}

void Win32Window::setArea(int x, int y, int w, int h, int cursor) {
    const RECT r{toPx(float(x)), toPx(float(y)), toPx(float(x + w)), toPx(float(y + h))};
    const int c = toPx(float(cursor));
    if (EqualRect(&r, &m_textArea) && c == m_textCursor) return;
    m_textArea = r;
    m_textCursor = c;
    placeIme();
}

void Win32Window::placeIme() {
    if (!m_textOn) return;
    Context c(m_hwnd);
    if (!c.imc) return;
    const POINT caret{m_textArea.left + m_textCursor, m_textArea.top};
    COMPOSITIONFORM comp{};
    comp.dwStyle = CFS_FORCE_POSITION;
    comp.ptCurrentPos = caret;
    ImmSetCompositionWindow(c.imc, &comp);
    CANDIDATEFORM cand{};
    cand.dwIndex = 0;
    cand.dwStyle = CFS_EXCLUDE;  // beside the text, never over it
    cand.ptCurrentPos = {caret.x, m_textArea.bottom};
    cand.rcArea = m_textArea;
    ImmSetCandidateWindow(c.imc, &cand);
}

bool Win32Window::imeMessage(UINT msg, WPARAM wp, LPARAM& lp, LRESULT& result) {
    switch (msg) {
        case WM_IME_SETCONTEXT:
            lp &= ~static_cast<LPARAM>(ISC_SHOWUICOMPOSITIONWINDOW);
            result = DefWindowProcW(m_hwnd, msg, wp, lp);
            return true;
        case WM_IME_STARTCOMPOSITION:
            m_composing = true;
            placeIme();
            return true;
        case WM_IME_COMPOSITION: {
            if (!m_textOn) return true;
            Context c(m_hwnd);
            if (!c.imc) return true;
            if (lp & GCS_RESULTSTR) {
                win32::Event e{};
                e.kind = Kind::Text;
                e.window = m_id;
                e.text = desktop::wideToUtf8(compositionString(c.imc, GCS_RESULTSTR));
                if (!e.text.empty()) win32::post(std::move(e));
            }
            if (lp & (GCS_COMPSTR | GCS_CURSORPOS | GCS_COMPATTR)) {
                const std::wstring text = compositionString(c.imc, GCS_COMPSTR);
                win32::Event e{};
                e.kind = Kind::Editing;
                e.window = m_id;
                e.text = desktop::wideToUtf8(text);
                // The clause being converted, else the caret.
                std::vector<BYTE> attrs(text.size());
                const LONG n = ImmGetCompositionStringW(c.imc, GCS_COMPATTR, attrs.data(), static_cast<DWORD>(attrs.size()));
                attrs.resize(n > 0 ? static_cast<size_t>(n) : 0);
                auto target = [&](size_t i) {
                    return i < attrs.size() && (attrs[i] == ATTR_TARGET_CONVERTED || attrs[i] == ATTR_TARGET_NOTCONVERTED);
                };
                size_t from = 0;
                while (from < attrs.size() && !target(from)) ++from;
                size_t to = from;
                while (target(to)) ++to;
                if (to > from) {
                    e.a = characters(text, from);
                    e.b = characters(text, to) - e.a;
                } else {
                    const LONG caret = ImmGetCompositionStringW(c.imc, GCS_CURSORPOS, nullptr, 0);
                    e.a = characters(text, caret > 0 ? static_cast<size_t>(caret) : 0);
                }
                win32::post(std::move(e));
            }
            return true;  // no WM_IME_CHAR / WM_CHAR for what was taken here
        }
        case WM_IME_ENDCOMPOSITION: {
            if (!m_composing) return true;
            m_composing = false;
            win32::Event e{};
            e.kind = Kind::Editing;
            e.window = m_id;
            win32::post(std::move(e));
            return true;
        }
        default:
            return false;
    }
}

void Win32Window::charMessage(wchar_t unit) {
    std::wstring s;
    if (IS_HIGH_SURROGATE(unit)) {
        m_highSurrogate = unit;
        return;
    }
    if (IS_LOW_SURROGATE(unit)) {
        if (!m_highSurrogate) return;
        s.push_back(m_highSurrogate);
    }
    m_highSurrogate = 0;
    if (unit < 0x20 || unit == 0x7F) return;  // Enter, Backspace, Ctrl+letter: keys, not text
    s.push_back(unit);
    win32::Event e{};
    e.kind = Kind::Text;
    e.window = m_id;
    e.text = desktop::wideToUtf8(s);
    e.flag = true;  // typed: only for a page that takes text when it gets here
    win32::post(std::move(e));
}

}  // namespace bro::platform
