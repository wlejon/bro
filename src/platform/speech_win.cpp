// speech.h on Windows: SAPI 5, speaking into memory. It drives both its own
// voices and the newer ones Windows installs with a language (OneCore).
#include "platform/speech.h"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#include <objbase.h>
#include <sapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwchar>

namespace bro::platform::speech {

namespace {

using Microsoft::WRL::ComPtr;

constexpr int kRate = 22050;
// SPDFID_WaveFormatEx, which only sapi.lib defines.
constexpr GUID kWaveFormat = {0xc31adbae, 0x527f, 0x4ff5, {0xa2, 0x30, 0xf6, 0x2b, 0xb6, 0x1f, 0xf7, 0x0c}};
constexpr const wchar_t* kOneCore = L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Speech_OneCore\\Voices";

struct ComScope {
    const bool owned = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    ~ComScope() {
        if (owned) CoUninitialize();
    }
};

std::wstring wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string utf8(const wchar_t* s) {
    const int n = s ? WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr) : 0;
    if (n <= 1) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), n, nullptr, nullptr);
    out.pop_back();
    return out;
}

// A string SAPI returns in CoTaskMem.
struct TaskString {
    wchar_t* s = nullptr;
    ~TaskString() { CoTaskMemFree(s); }
};

void addVoices(const wchar_t* category, std::vector<Voice>& out) {
    ComPtr<ISpObjectTokenCategory> cat;
    ComPtr<IEnumSpObjectTokens> tokens;
    if (FAILED(CoCreateInstance(__uuidof(SpObjectTokenCategory), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&cat))) ||
        FAILED(cat->SetId(category, FALSE)))
        return;
    TaskString standard;
    cat->GetDefaultTokenId(&standard.s);
    if (cat->EnumTokens(nullptr, nullptr, &tokens) != S_OK) return;
    ComPtr<ISpObjectToken> token;
    while (tokens->Next(1, token.ReleaseAndGetAddressOf(), nullptr) == S_OK) {
        TaskString id, name, language;
        ComPtr<ISpDataKey> attributes;
        if (FAILED(token->GetId(&id.s)) || FAILED(token->OpenKey(L"Attributes", &attributes))) continue;
        attributes->GetStringValue(L"Name", &name.s);
        attributes->GetStringValue(L"Language", &language.s);  // hex LCIDs, "409;9"
        Voice v;
        v.id = utf8(id.s);
        v.name = utf8(name.s);
        // Windows installs some voices for both, the older as "... Desktop".
        const std::string suffix = " Desktop";
        if (v.name.size() > suffix.size() && v.name.compare(v.name.size() - suffix.size(), suffix.size(), suffix) == 0)
            v.name.resize(v.name.size() - suffix.size());
        if (v.name.empty() || std::any_of(out.begin(), out.end(), [&](const Voice& o) { return o.name == v.name; }))
            continue;
        wchar_t tag[LOCALE_NAME_MAX_LENGTH] = {};
        const LCID lcid = language.s ? static_cast<LCID>(std::wcstoul(language.s, nullptr, 16)) : 0;
        if (lcid) LCIDToLocaleName(lcid, tag, LOCALE_NAME_MAX_LENGTH, 0);
        v.lang = utf8(tag);
        v.isDefault = standard.s && id.s && std::wcscmp(standard.s, id.s) == 0;
        out.push_back(std::move(v));
    }
}

std::vector<Voice> listVoices() {
    std::vector<Voice> all;
    addVoices(kOneCore, all);
    addVoices(SPCAT_VOICES, all);
    // Each kind has a default of its own; one is enough.
    bool found = false;
    for (Voice& v : all) {
        v.isDefault = v.isDefault && !found;
        found = found || v.isDefault;
    }
    if (!found && !all.empty()) all.front().isDefault = true;
    return all;
}

// The text as SAPI's XML, and which character of the text each of its is.
std::wstring markup(const std::wstring& text, double pitch, std::vector<uint32_t>& origin) {
    const int middle = static_cast<int>(std::lround(std::clamp((pitch - 1.0) * 10.0, -10.0, 10.0)));
    std::wstring xml = L"<pitch absmiddle=\"" + std::to_wstring(middle) + L"\"/>";
    origin.assign(xml.size(), 0);
    for (size_t i = 0; i < text.size(); ++i) {
        const wchar_t c = text[i];
        if (c == L'<') xml += L"&lt;";
        else if (c == L'>') xml += L"&gt;";
        else if (c == L'&') xml += L"&amp;";
        else xml += c < 0x20 ? L' ' : c;
        origin.resize(xml.size(), static_cast<uint32_t>(i));
    }
    origin.push_back(static_cast<uint32_t>(text.size()));
    return xml;
}

}  // namespace

std::vector<Voice> voices() {
    const ComScope com;
    return listVoices();
}

bool render(const Request& request, Rendered& out, const std::atomic<bool>& cancelled) {
    const ComScope com;
    ComPtr<ISpVoice> voice;
    ComPtr<IStream> memory;
    ComPtr<ISpStream> stream;
    if (FAILED(CoCreateInstance(__uuidof(SpVoice), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&voice))) ||
        FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &memory)) ||
        FAILED(CoCreateInstance(__uuidof(SpStream), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&stream))))
        return false;
    WAVEFORMATEX format = {};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = 1;
    format.nSamplesPerSec = kRate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = 2;
    format.nAvgBytesPerSec = kRate * 2;
    if (FAILED(stream->SetBaseStream(memory.Get(), kWaveFormat, &format)) || FAILED(voice->SetOutput(stream.Get(), FALSE)))
        return false;

    const std::vector<Voice> all = listVoices();
    if (const Voice* chosen = chooseVoice(all, request)) {
        ComPtr<ISpObjectToken> token;
        if (SUCCEEDED(CoCreateInstance(__uuidof(SpObjectToken), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&token))) &&
            SUCCEEDED(token->SetId(nullptr, wide(chosen->id).c_str(), FALSE)))
            voice->SetVoice(token.Get());
    } else {
        return false;
    }
    // SAPI's rate is of steps, ten of which are three times as fast.
    const double rate = std::clamp(request.rate, 0.1, 10.0);
    voice->SetRate(static_cast<long>(std::lround(std::clamp(10.0 * std::log(rate) / std::log(3.0), -10.0, 10.0))));
    const ULONGLONG interest = SPFEI(SPEI_WORD_BOUNDARY) | SPFEI(SPEI_SENTENCE_BOUNDARY);
    voice->SetInterest(interest, interest);

    std::vector<uint32_t> origin;
    const std::wstring xml = markup(wide(request.text), request.pitch, origin);
    if (FAILED(voice->Speak(xml.c_str(), SPF_ASYNC | SPF_IS_XML | SPF_PARSE_SAPI, nullptr))) return false;
    auto takeEvents = [&] {
        SPEVENT e = {};
        ULONG got = 0;
        while (voice->GetEvents(1, &e, &got) == S_OK && got == 1) {
            if (e.eEventId != SPEI_WORD_BOUNDARY && e.eEventId != SPEI_SENTENCE_BOUNDARY) continue;
            const size_t from = std::min(static_cast<size_t>(e.lParam), origin.size() - 1);
            const size_t to = std::min(from + static_cast<size_t>(e.wParam), origin.size() - 1);
            Boundary b;
            b.seconds = static_cast<double>(e.ullAudioStreamOffset) / (kRate * 2.0);
            b.index = origin[from];
            b.length = origin[to] - origin[from];
            b.sentence = e.eEventId == SPEI_SENTENCE_BOUNDARY;
            out.boundaries.push_back(b);
        }
    };
    while (voice->WaitUntilDone(20) == S_FALSE) {
        takeEvents();
        if (!cancelled.load(std::memory_order_relaxed)) continue;
        voice->Speak(nullptr, SPF_PURGEBEFORESPEAK, nullptr);
        return false;
    }
    takeEvents();
    voice->SetOutput(nullptr, FALSE);

    STATSTG stat = {};
    HGLOBAL block = nullptr;
    if (FAILED(memory->Stat(&stat, STATFLAG_NONAME)) || FAILED(GetHGlobalFromStream(memory.Get(), &block))) return false;
    const auto count = static_cast<size_t>(stat.cbSize.QuadPart / 2);
    const auto* pcm = static_cast<const int16_t*>(GlobalLock(block));
    if (!pcm) return false;
    out.samples.resize(count);
    for (size_t i = 0; i < count; ++i) out.samples[i] = static_cast<float>(pcm[i]) / 32768.0f;
    GlobalUnlock(block);
    out.sampleRate = kRate;
    return true;
}

}  // namespace bro::platform::speech
