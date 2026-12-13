#include "filter.hpp"
#include "polaris/registration.hpp"
namespace {
using namespace pfds;
HMODULE module;
class Factory final : public pfds::Unknown<IClassFactory> {
  public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
        return expose(id, IID_IClassFactory, out);
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown *outer, REFIID id, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (outer)
            return CLASS_E_NOAGGREGATION;
        try {
            auto f = new Filter;
            auto hr = f->QueryInterface(id, out);
            f->Release();
            return hr;
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock)
            ++live;
        else
            --live;
        return S_OK;
    }
};
HRESULT mapperEntry(bool install) {
    ComPtr<IFilterMapper2> mapper;
    auto hr =
        CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_IFilterMapper2,
                         reinterpret_cast<void **>(mapper.GetAddressOf()));
    if (FAILED(hr))
        return hr;
    if (!install) {
        hr = mapper->UnregisterFilter(&CLSID_LegacyAmFilterCategory, nullptr, filterId);
        return hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ? S_OK : hr;
    }
    REGPINTYPES media{&MEDIATYPE_Video, &nv12};
    REGFILTERPINS2 pins[2]{};
    for (auto &pin : pins) {
        pin.cInstances = 1;
        pin.nMediaTypes = 1;
        pin.lpMediaType = &media;
    }
    pins[1].dwFlags = REG_PINFLAG_B_OUTPUT;
    REGFILTER2 entry{};
    entry.dwVersion = 2;
    entry.dwMerit = MERIT_DO_NOT_USE;
    entry.cPins2 = 2;
    entry.rgPins2 = pins;
    return mapper->RegisterFilter(filterId, title, nullptr, &CLSID_LegacyAmFilterCategory, nullptr,
                                  &entry);
}
HRESULT registration(bool install) {
    auto existing = pfreg::checkOwner(module, filterId);
    if (FAILED(existing))
        return existing;
    if (!install && existing == S_FALSE)
        return S_OK;
    auto init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE)
        return init;
    HRESULT hr = S_OK;
    if (install) {
        if (existing == S_FALSE)
            hr = pfreg::registerClass(module, filterId, true);
        if (SUCCEEDED(hr))
            hr = mapperEntry(true);
        if (FAILED(hr) && existing == S_FALSE && pfreg::checkOwner(module, filterId) == S_OK)
            pfreg::registerClass(module, filterId, false);
    } else {
        hr = mapperEntry(false);
        if (SUCCEEDED(hr))
            hr = pfreg::registerClass(module, filterId, false);
    }
    if (SUCCEEDED(init))
        CoUninitialize();
    return hr;
}
} // namespace
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH)
        module = instance;
    return TRUE;
}
STDAPI DllCanUnloadNow() {
    return pfds::live.load() ? S_FALSE : S_OK;
}
STDAPI DllGetClassObject(REFCLSID cls, REFIID id, void **out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (cls != pfds::filterId)
        return CLASS_E_CLASSNOTAVAILABLE;
    auto f = new (std::nothrow) Factory;
    if (!f)
        return E_OUTOFMEMORY;
    auto hr = f->QueryInterface(id, out);
    f->Release();
    return hr;
}
STDAPI DllRegisterServer() {
    return registration(true);
}
STDAPI DllUnregisterServer() {
    return registration(false);
}
