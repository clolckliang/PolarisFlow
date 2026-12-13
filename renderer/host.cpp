#include "ids.hpp"
#include "polaris/flow.hpp"
#include "probe.hpp"
#include <atomic>
#include <cstring>
#include <cwchar>
#include <dshow.h>
#include <new>
#include <olectl.h>
#include <strsafe.h>

namespace {
using namespace pfvr;
std::atomic<long> objects{0};
HMODULE module;
constexpr wchar_t name[] = L"PolarisFlow (MPC-VR)";
constexpr wchar_t title[] = L"PolarisFlow";

template <class Interface> class Object : public Interface {
    std::atomic<ULONG> refs{1};

  public:
    Object() { ++objects; }
    virtual ~Object() { --objects; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        auto count = --refs;
        if (!count)
            delete this;
        return count;
    }
    HRESULT give(void **out) {
        *out = static_cast<Interface *>(this);
        AddRef();
        return S_OK;
    }
};

// Only ISpecifyPropertyPages is replaced. All pins, clocks and sample delivery belong to MPC-VR.
class Renderer final : public Object<ISpecifyPropertyPages> {
    IUnknown *inner = nullptr;

  public:
    HRESULT init() {
        auto create = [&](REFCLSID cls) {
            return CoCreateInstance(cls, this, CLSCTX_INPROC_SERVER, IID_IUnknown,
                                    reinterpret_cast<void **>(&inner));
        };
        auto hr = create(backendId);
        return hr == REGDB_E_CLASSNOTREG ? create(stockId) : hr;
    }
    ~Renderer() override {
        if (inner)
            inner->Release();
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (iid == IID_IUnknown || iid == IID_ISpecifyPropertyPages)
            return give(out);
        return inner ? inner->QueryInterface(iid, out) : E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetPages(CAUUID *out) override {
        if (!out)
            return E_POINTER;
        *out = {};
        if (!inner)
            return E_UNEXPECTED;
        ISpecifyPropertyPages *original = nullptr;
        HRESULT hr =
            inner->QueryInterface(IID_ISpecifyPropertyPages, reinterpret_cast<void **>(&original));
        if (FAILED(hr))
            return hr;
        CAUUID pages{};
        hr = original->GetPages(&pages);
        original->Release();
        if (FAILED(hr))
            return hr;
        auto list = static_cast<GUID *>(
            CoTaskMemRealloc(pages.pElems, (size_t(pages.cElems) + 1) * sizeof(GUID)));
        if (!list) {
            CoTaskMemFree(pages.pElems);
            return E_OUTOFMEMORY;
        }
        list[pages.cElems] = pageId;
        out->pElems = list;
        out->cElems = pages.cElems + 1;
        return S_OK;
    }
};

class Page final : public Object<IPropertyPage> {
    HWND window = nullptr;
    IUnknown *owner = nullptr;
    IPropertyPageSite *site = nullptr;

  public:
    ~Page() override {
        Deactivate();
        SetObjects(0, nullptr);
        SetPageSite(nullptr);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        return iid == IID_IUnknown || iid == IID_IPropertyPage ? give(out) : E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE SetPageSite(IPropertyPageSite *next) override {
        if (next)
            next->AddRef();
        if (site)
            site->Release();
        site = next;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetObjects(ULONG n, IUnknown **targets) override {
        if (n > 1 || (n && (!targets || !targets[0])))
            return E_INVALIDARG;
        if (n)
            targets[0]->AddRef();
        if (owner)
            owner->Release();
        owner = n ? targets[0] : nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPageInfo(PROPPAGEINFO *info) override {
        if (!info)
            return E_POINTER;
        *info = {};
        info->cb = sizeof(*info);
        info->size = {430, 165};
        auto text = static_cast<wchar_t *>(CoTaskMemAlloc(sizeof(title)));
        if (!text)
            return E_OUTOFMEMORY;
        std::memcpy(text, title, sizeof(title));
        info->pszTitle = text;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Activate(HWND parent, LPCRECT r, BOOL) override {
        if (!r || !parent)
            return E_INVALIDARG;
        if (window)
            return E_UNEXPECTED;
        wchar_t text[512]{};
        IProbe *probe = nullptr;
        Snapshot s{};
        HRESULT state = E_NOINTERFACE;
        if (owner && SUCCEEDED(owner->QueryInterface(probeId, reinterpret_cast<void **>(&probe)))) {
            state = probe->ReadTimeline(&s);
            probe->Release();
        }
        // Exercise both schedulers without subscribing to or modifying the playback graph.
        polaris::Cadence c({24, 1}, {60, 1});
        c.next();
        auto phase = c.next().phase;
        const auto slots = mfg::AutoDisplaySlots(0, 416667, 0, 60.0);
        StringCchPrintfW(text, 512,
                         L"PolarisFlow 0.2  |  PF interpolation off\r\n\r\n"
                         L"24 to 60 fps example: %u slots, first phase %.2f\r\n"
                         L"PTS snapshot: %ls\r\nSamples: %llu    Estimated 60 Hz slots: %llu\r\n"
                         L"Reopen this page to refresh. No frames are injected.",
                         slots, phase,
                         state == S_OK      ? L"enabled"
                         : state == S_FALSE ? L"disabled"
                                            : L"no Edition probe",
                         static_cast<unsigned long long>(s.samples),
                         static_cast<unsigned long long>(s.slots));
        window = CreateWindowExW(0, L"STATIC", text, WS_CHILD | SS_LEFT | SS_NOPREFIX, r->left,
                                 r->top, r->right - r->left, r->bottom - r->top, parent, nullptr,
                                 module, nullptr);
        if (!window)
            return E_FAIL;
        SendMessageW(window, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)),
                     TRUE);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Deactivate() override {
        if (window)
            DestroyWindow(window);
        window = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Show(UINT cmd) override {
        if (!window)
            return E_UNEXPECTED;
        ShowWindow(window, cmd);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Move(LPCRECT r) override {
        if (!r || !window)
            return E_INVALIDARG;
        return MoveWindow(window, r->left, r->top, r->right - r->left, r->bottom - r->top, TRUE)
                   ? S_OK
                   : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE IsPageDirty() override { return S_FALSE; }
    HRESULT STDMETHODCALLTYPE Apply() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Help(LPCOLESTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TranslateAccelerator(MSG *) override { return S_FALSE; }
};

class Factory final : public Object<IClassFactory> {
    bool page;

  public:
    explicit Factory(bool p) : page(p) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        return iid == IID_IUnknown || iid == IID_IClassFactory ? give(out) : E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown *outer, REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (outer)
            return CLASS_E_NOAGGREGATION;
        if (page) {
            auto p = new (std::nothrow) Page;
            if (!p)
                return E_OUTOFMEMORY;
            auto hr = p->QueryInterface(iid, out);
            p->Release();
            return hr;
        }
        auto p = new (std::nothrow) Renderer;
        if (!p)
            return E_OUTOFMEMORY;
        auto hr = p->init();
        if (SUCCEEDED(hr))
            hr = p->QueryInterface(iid, out);
        p->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock)
            ++objects;
        else
            --objects;
        return S_OK;
    }
};
} // namespace
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH)
        module = instance;
    return TRUE;
}
STDAPI DllCanUnloadNow() {
    return objects.load() ? S_FALSE : S_OK;
}
STDAPI DllGetClassObject(REFCLSID cls, REFIID iid, void **out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (cls != pfvr::pageId && cls != pfvr::hostId)
        return CLASS_E_CLASSNOTAVAILABLE;
    auto f = new (std::nothrow) Factory(cls == pfvr::pageId);
    if (!f)
        return E_OUTOFMEMORY;
    auto hr = f->QueryInterface(iid, out);
    f->Release();
    return hr;
}

namespace {
// Refuse to overwrite or uninstall another copy. S_FALSE indicates a free class ID.
HRESULT checkOwner(REFCLSID cls) {
    wchar_t key[80] = L"CLSID\\";
    if (!StringFromGUID2(cls, key + 6, 40))
        return E_FAIL;
    HKEY h = nullptr;
    LONG code = RegOpenKeyExW(HKEY_CLASSES_ROOT, key, 0, KEY_READ, &h);
    if (code == ERROR_FILE_NOT_FOUND)
        return S_FALSE;
    if (code != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(code);
    wchar_t existing[MAX_PATH]{}, current[MAX_PATH]{};
    DWORD bytes = sizeof(existing);
    code = RegGetValueW(h, L"InprocServer32", nullptr, RRF_RT_REG_SZ, nullptr, existing, &bytes);
    RegCloseKey(h);
    DWORD count = GetModuleFileNameW(module, current, MAX_PATH);
    if (code != ERROR_SUCCESS || !count || count >= MAX_PATH ||
        CompareStringOrdinal(existing, -1, current, -1, TRUE) != CSTR_EQUAL)
        return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
    return S_OK;
}
HRESULT registerClass(REFCLSID cls, bool install) {
    wchar_t key[80] = L"CLSID\\";
    if (!StringFromGUID2(cls, key + 6, 40))
        return E_FAIL;
    if (!install) {
        LONG code = RegDeleteTreeW(HKEY_CLASSES_ROOT, key);
        return code == ERROR_FILE_NOT_FOUND ? S_OK : HRESULT_FROM_WIN32(code);
    }
    wchar_t path[MAX_PATH];
    DWORD count = GetModuleFileNameW(module, path, MAX_PATH);
    if (!count || count >= MAX_PATH)
        return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
    auto pathValue = reinterpret_cast<const BYTE *>(path);
    StringCchCatW(key, 80, L"\\InprocServer32");
    HKEY h = nullptr;
    LONG code =
        RegCreateKeyExW(HKEY_CLASSES_ROOT, key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &h, nullptr);
    if (code != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(code);
    code = RegSetValueExW(h, nullptr, 0, REG_SZ, pathValue, (count + 1) * sizeof(wchar_t));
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
        REGPINTYPES media{&MEDIATYPE_Video, &GUID_NULL};
        REGFILTERPINS2 pin{};
        pin.dwFlags = REG_PINFLAG_B_RENDERER;
        pin.cInstances = 1;
        pin.nMediaTypes = 1;
        pin.lpMediaType = &media;
        REGFILTER2 filter{};
        filter.dwVersion = 2;
        filter.dwMerit = MERIT_DO_NOT_USE;
        filter.cPins2 = 1;
        filter.rgPins2 = &pin;
        hr = mapper->RegisterFilter(hostId, name, nullptr, &CLSID_LegacyAmFilterCategory, nullptr,
                                    &filter);
    } else {
        hr = mapper->UnregisterFilter(&CLSID_LegacyAmFilterCategory, nullptr, hostId);
        if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND))
            hr = S_OK;
    }
    mapper->Release();
    return hr;
}
HRESULT registration(bool install) {
    auto page = checkOwner(pageId), host = checkOwner(hostId);
    if (FAILED(page) || FAILED(host))
        return FAILED(page) ? page : host;
    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE)
        return init;
    HRESULT hr = S_OK;
    if (install) {
        if (page == S_FALSE)
            hr = registerClass(pageId, true);
        if (SUCCEEDED(hr) && host == S_FALSE)
            hr = registerClass(hostId, true);
        if (SUCCEEDED(hr))
            hr = registerFilter(true);
        if (FAILED(hr)) {
            if (host == S_FALSE && checkOwner(hostId) == S_OK)
                registerClass(hostId, false);
            if (page == S_FALSE && checkOwner(pageId) == S_OK)
                registerClass(pageId, false);
        }
    } else {
        if (host == S_OK) {
            hr = registerFilter(false);
            if (SUCCEEDED(hr))
                hr = registerClass(hostId, false);
        }
        if (SUCCEEDED(hr) && page == S_OK)
            hr = registerClass(pageId, false);
    }
    if (SUCCEEDED(init))
        CoUninitialize();
    return hr;
}
} // namespace
STDAPI DllRegisterServer() {
    return registration(true);
}
STDAPI DllUnregisterServer() {
    return registration(false);
}
