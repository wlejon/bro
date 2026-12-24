// Drops from other applications onto a bro window: an OLE drop target for
// files and text. (A drag the page started is win32_drag.cpp's.)
#include "platform/desktop_platform.h"
#include "platform/win32/win32_window.h"
#include "util/log.h"

#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>

namespace bro::platform::win32 {

namespace {

bool offers(IDataObject* data, CLIPFORMAT format) {
    FORMATETC fe{format, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    return data->QueryGetData(&fe) == S_OK;
}

template <class Read>
void withData(IDataObject* data, CLIPFORMAT format, Read&& read) {
    FORMATETC fe{format, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    if (FAILED(data->GetData(&fe, &medium))) return;
    if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal) read(medium.hGlobal);
    ReleaseStgMedium(&medium);
}

class DropTarget final : public IDropTarget {
public:
    explicit DropTarget(HWND hwnd) : hwnd_(hwnd) {
        // Shows the source's picture of what is dragged over the window too.
        CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper_));
    }
    ~DropTarget() {
        if (helper_) helper_->Release();
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *out = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }
    STDMETHODIMP_(ULONG) Release() override {
        const LONG n = InterlockedDecrement(&ref_);
        if (n == 0) delete this;
        return static_cast<ULONG>(n);
    }

    STDMETHODIMP DragEnter(IDataObject* data, DWORD, POINTL at, DWORD* effect) override {
        takes_ = offers(data, CF_HDROP) || offers(data, CF_UNICODETEXT);
        *effect = answer(*effect);
        POINT p{at.x, at.y};
        if (helper_) helper_->DragEnter(hwnd_, data, &p, *effect);
        return S_OK;
    }
    STDMETHODIMP DragOver(DWORD, POINTL at, DWORD* effect) override {
        *effect = answer(*effect);
        POINT p{at.x, at.y};
        if (helper_) helper_->DragOver(&p, *effect);
        return S_OK;
    }
    STDMETHODIMP DragLeave() override {
        if (helper_) helper_->DragLeave();
        return S_OK;
    }
    STDMETHODIMP Drop(IDataObject* data, DWORD, POINTL at, DWORD* effect) override {
        *effect = answer(*effect);
        POINT p{at.x, at.y};
        if (helper_) helper_->Drop(data, &p, *effect);
        const Win32Window* window = windowOf(hwnd_);
        if (!window || *effect == DROPEFFECT_NONE) return S_OK;

        ScreenToClient(hwnd_, &p);
        Event e{};
        e.window = window->windowId();
        e.x = static_cast<float>(p.x) / window->cssScale();
        e.y = static_cast<float>(p.y) / window->cssScale();
        if (offers(data, CF_HDROP)) {
            e.kind = Event::Kind::DropFiles;
            withData(data, CF_HDROP, [&](HGLOBAL h) {
                const auto drop = static_cast<HDROP>(h);
                const UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
                for (UINT i = 0; i < n; ++i) {
                    std::wstring path(DragQueryFileW(drop, i, nullptr, 0) + 1, L'\0');
                    path.resize(DragQueryFileW(drop, i, path.data(), static_cast<UINT>(path.size())));
                    e.paths.push_back(desktop::wideToUtf8(path));
                }
            });
            if (!e.paths.empty()) post(std::move(e));
        } else {
            e.kind = Event::Kind::DropText;
            withData(data, CF_UNICODETEXT, [&](HGLOBAL h) {
                if (const auto* w = static_cast<const wchar_t*>(GlobalLock(h))) {
                    const size_t cap = GlobalSize(h) / sizeof(wchar_t);
                    e.text = desktop::wideToUtf8(std::wstring(w, std::find(w, w + cap, L'\0')));
                    GlobalUnlock(h);
                }
            });
            // CRLF is the clipboard format's; the page's text has LF.
            e.text.erase(std::remove(e.text.begin(), e.text.end(), '\r'), e.text.end());
            if (!e.text.empty()) post(std::move(e));
        }
        return S_OK;
    }

private:
    DWORD answer(DWORD allowed) const {
        if (!takes_) return DROPEFFECT_NONE;
        if (allowed & DROPEFFECT_COPY) return DROPEFFECT_COPY;
        // Our own drag may allow only a move; from another application a
        // move would have it delete what the page merely read.
        if (ownDragActive() && (allowed & DROPEFFECT_MOVE)) return DROPEFFECT_MOVE;
        return allowed & DROPEFFECT_LINK;
    }

    LONG ref_ = 1;
    HWND hwnd_;
    IDropTargetHelper* helper_ = nullptr;
    bool takes_ = false;
};

}  // namespace

void registerDropTarget(HWND hwnd) {
    auto* target = new DropTarget(hwnd);
    const HRESULT hr = RegisterDragDrop(hwnd, target);
    if (FAILED(hr)) LOG_WARN("RegisterDragDrop failed (0x%08lx)", static_cast<unsigned long>(hr));
    target->Release();  // the registration holds it
}

}  // namespace bro::platform::win32
