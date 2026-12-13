// COM entry points for PolarisFlowFRC.ax. Registration never overwrites another copy.
#include "frc/filter.hpp"
#include "ids.hpp"
#include <atomic>
#include <cstdio>
#include <cwchar>
#include <dshow.h>
#include <new>
#include <strsafe.h>

namespace {
HMODULE module = nullptr;
std::atomic<long> servers{0};
void note(const wchar_t *step, HRESULT hr);

class Factory final : public IClassFactory {
    std::atomic<ULONG> refs_{1};
    bool page_;
    ~Factory() { --servers; }

  public:
    explicit Factory(bool page) : page_(page) { ++servers; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IClassFactory)
            return E_NOINTERFACE;
        *out = this;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        auto left = --refs_;
        if (!left)
            delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown *outer, REFIID iid, void **out) override {
        // Players may create the renderer through COM aggregation; the outer
        // unknown is not needed because we hand out our own interfaces.
        (void)outer;
        const HRESULT hr = page_ ? pfvr::createPage(iid, out) : pfvr::createFilter(iid, out);
        note(L"create", hr);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock)
            ++servers;
        else
            --servers;
        return S_OK;
    }
};

HRESULT classPath(wchar_t *path, DWORD size) {
    const DWORD count = GetModuleFileNameW(module, path, size);
    return count && count < size ? S_OK : HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
}

HRESULT registerClass(const GUID &id, bool install) {
    wchar_t key[96] = L"CLSID\\";
    if (!StringFromGUID2(id, key + 6, 40))
        return E_FAIL;
    if (!install)
        return HRESULT_FROM_WIN32(RegDeleteTreeW(HKEY_CLASSES_ROOT, key));
    wchar_t path[MAX_PATH];
    HRESULT hr = classPath(path, MAX_PATH);
    if (FAILED(hr))
        return hr;
    StringCchCatW(key, 96, L"\\InprocServer32");
    HKEY h = nullptr;
    LONG code =
        RegCreateKeyExW(HKEY_CLASSES_ROOT, key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &h, nullptr);
    if (code != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(code);
    const DWORD bytes = DWORD((wcslen(path) + 1) * sizeof(wchar_t));
    code = RegSetValueExW(h, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE *>(path), bytes);
    if (code == ERROR_SUCCESS)
        code = RegSetValueExW(h, L"ThreadingModel", 0, REG_SZ,
                              reinterpret_cast<const BYTE *>(L"Both"), sizeof(L"Both"));
    RegCloseKey(h);
    return HRESULT_FROM_WIN32(code);
}

HRESULT registerFilter(bool install) {
    IFilterMapper2 *mapper = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IFilterMapper2, reinterpret_cast<void **>(&mapper));
    if (FAILED(hr))
        return hr;
    if (install) {
        REGPINTYPES types[3]{{&MEDIATYPE_Video, &MEDIASUBTYPE_NV12},
                             {&MEDIATYPE_Video, &pfvr::subtypeP010},
                             {&MEDIATYPE_Video, &pfvr::subtypeP016}};
#ifdef PF_RENDERER_MODE
        REGFILTERPINS2 pins[1]{};
        pins[0].cInstances = 1;
        pins[0].nMediaTypes = 3;
        pins[0].lpMediaType = types;
        REGFILTER2 filter{};
        filter.dwVersion = 2;
        filter.dwMerit = MERIT_PREFERRED;
        filter.cPins2 = 1;
        filter.rgPins2 = pins;
        hr = mapper->RegisterFilter(pfvr::rendererId, L"PolarisFlow Renderer", nullptr,
                                    &CLSID_LegacyAmFilterCategory, nullptr, &filter);
#else
        REGFILTERPINS2 pins[2]{};
        pins[0].cInstances = 1;
        pins[0].nMediaTypes = 3;
        pins[0].lpMediaType = types;
        pins[1].dwFlags = REG_PINFLAG_B_OUTPUT;
        pins[1].cInstances = 1;
        pins[1].nMediaTypes = 3;
        pins[1].lpMediaType = types;
        REGFILTER2 filter{};
        filter.dwVersion = 2;
        filter.dwMerit = MERIT_DO_NOT_USE;
        filter.cPins2 = 2;
        filter.rgPins2 = pins;
        hr = mapper->RegisterFilter(pfvr::frcId, L"PolarisFlow FRC", nullptr,
                                    &CLSID_LegacyAmFilterCategory, nullptr, &filter);
#endif
    } else {
#ifdef PF_RENDERER_MODE
        hr = mapper->UnregisterFilter(&CLSID_LegacyAmFilterCategory, nullptr, pfvr::rendererId);
#else
        hr = mapper->UnregisterFilter(&CLSID_LegacyAmFilterCategory, nullptr, pfvr::frcId);
#endif
        if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND))
            hr = S_OK;
    }
    mapper->Release();
    return hr;
}

// regsvr32 hides the returned HRESULT; leave a short trail in %TEMP% instead.
void note(const wchar_t *step, HRESULT hr) {
    wchar_t path[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, path))
        return;
    StringCchCatW(path, MAX_PATH, L"PolarisFlowFRC-install.log");
    FILE *file = nullptr;
    if (_wfopen_s(&file, path, L"a, ccs=UTF-8") != 0 || !file)
        return;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    std::fwprintf(file, L"%04u-%02u-%02u %02u:%02u:%02u %ls hr=0x%08lX\n", now.wYear, now.wMonth,
                  now.wDay, now.wHour, now.wMinute, now.wSecond, step,
                  static_cast<unsigned long>(hr));
    std::fclose(file);
}
} // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH)
        module = instance;
    return TRUE;
}

STDAPI DllCanUnloadNow() {
    return (pfvr::liveObjects() || servers.load()) ? S_FALSE : S_OK;
}

STDAPI DllGetClassObject(REFCLSID cls, REFIID iid, void **out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    {
        wchar_t line[128]{};
        StringCchPrintfW(line, 128, L"dll: GetClassObject cls=%08lX iid=%08lX",
                         static_cast<unsigned long>(cls.Data1),
                         static_cast<unsigned long>(iid.Data1));
        note(line, S_OK);
    }
    if (cls != pfvr::frcId && cls != pfvr::frcPageId
#ifdef PF_RENDERER_MODE
        && cls != pfvr::rendererId
        && cls != pfvr::stockId
#endif
    )
        return CLASS_E_CLASSNOTAVAILABLE;
    auto *factory = new (std::nothrow) Factory(cls == pfvr::frcPageId);
    if (!factory)
        return E_OUTOFMEMORY;
    const HRESULT hr = factory->QueryInterface(iid, out);
    factory->Release();
    return hr;
}

STDAPI DllRegisterServer() {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    HRESULT hr = registerClass(pfvr::frcPageId, true);
    if (SUCCEEDED(hr))
#ifdef PF_RENDERER_MODE
        hr = registerClass(pfvr::rendererId, true);
#else
        hr = registerClass(pfvr::frcId, true);
#endif
    note(L"register class", hr);
    if (SUCCEEDED(hr)) {
        // Filter-list registration is optional: a player can add the filter by CLSID.
        const HRESULT mapped = registerFilter(true);
        note(L"register filter", mapped);
    }
    if (SUCCEEDED(init))
        CoUninitialize();
    return hr;
}

STDAPI DllUnregisterServer() {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    note(L"unregister filter", registerFilter(false));
    HRESULT hr =
#ifdef PF_RENDERER_MODE
        registerClass(pfvr::rendererId, false);
#else
        registerClass(pfvr::frcId, false);
#endif
    if (SUCCEEDED(hr))
        hr = registerClass(pfvr::frcPageId, false);
    note(L"unregister class", hr);
    if (SUCCEEDED(init))
        CoUninitialize();
    return hr;
}
