// Registration-free COM checks. --backend also activates a registered x64 MPC Video Renderer.
#include "ids.hpp"
#include "probe.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dshow.h>
#include <olectl.h>
#include <shellapi.h>

namespace {
void require(bool ok, const char *what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        std::exit(1);
    }
}
void check(HRESULT hr, const char *what) {
    if (FAILED(hr)) {
        std::fprintf(stderr, "FAIL: %s (HRESULT 0x%08lx)\n", what, static_cast<unsigned long>(hr));
        std::exit(1);
    }
}
} // namespace
int main(int argc, char **argv) {
    if (argc < 2 || argc > 3 || (argc == 3 && std::strcmp(argv[2], "--backend") != 0)) {
        std::fputs("pf-ax-check PolarisFlow.ax [--backend]\n", stderr);
        return 2;
    }
    check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), "COM initialization");
    auto path = GetCommandLineW();
    int count = 0;
    auto args = CommandLineToArgvW(path, &count);
    require(args && count >= 2, "command line");
    wchar_t full[32768];
    auto length = GetFullPathNameW(args[1], 32768, full, nullptr);
    LocalFree(args);
    require(length && length < 32768, "path");
    auto dll = LoadLibraryExW(full, nullptr,
                              LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll)
        std::fprintf(stderr, "LoadLibrary error %lu\n", GetLastError());
    require(dll != nullptr, "loading adapter");
    auto factory = reinterpret_cast<HRESULT(WINAPI *)(REFCLSID, REFIID, void **)>(
        GetProcAddress(dll, "DllGetClassObject"));
    auto unload = reinterpret_cast<HRESULT(WINAPI *)()>(GetProcAddress(dll, "DllCanUnloadNow"));
    require(factory && unload && GetProcAddress(dll, "DllRegisterServer") &&
                GetProcAddress(dll, "DllUnregisterServer"),
            "COM exports");
    IClassFactory *f = nullptr;
    require(factory(pfvr::stockId, IID_IClassFactory, (void **)&f) == CLASS_E_CLASSNOTAVAILABLE,
            "stock ID must not be claimed");
    check(factory(pfvr::pageId, IID_IClassFactory, (void **)&f), "page class");
    require(unload() == S_FALSE, "factory lifetime");
    IPropertyPage *page = nullptr;
    check(f->CreateInstance(nullptr, IID_IPropertyPage, (void **)&page), "property page");
    f->Release();
    PROPPAGEINFO info{};
    check(page->GetPageInfo(&info), "page info");
    require(info.pszTitle && lstrcmpW(info.pszTitle, L"PolarisFlow") == 0, "page title");
    CoTaskMemFree(info.pszTitle);
    page->Release();
    check(factory(pfvr::hostId, IID_IClassFactory, (void **)&f), "renderer class");
    if (argc == 3) {
        IBaseFilter *filter = nullptr;
        check(f->CreateInstance(nullptr, IID_IBaseFilter, (void **)&filter),
              "MPC-VR backend activation");
        ISpecifyPropertyPages *pages = nullptr;
        check(filter->QueryInterface(IID_ISpecifyPropertyPages, (void **)&pages), "property pages");
        CAUUID list{};
        check(pages->GetPages(&list), "enumerate pages");
        require(list.cElems >= 2 && list.pElems[list.cElems - 1] == pfvr::pageId, "appended page");
        CoTaskMemFree(list.pElems);
        pages->Release();
        IEnumPins *pins = nullptr;
        check(filter->EnumPins(&pins), "renderer pins");
        IPin *pin = nullptr;
        require(pins->Next(1, &pin, nullptr) == S_OK, "first pin");
        PIN_DIRECTION dir{};
        check(pin->QueryDirection(&dir), "pin direction");
        require(dir == PINDIR_INPUT, "input pin");
        pin->Release();
        pins->Release();
        pfvr::IProbe *probe = nullptr;
        if (SUCCEEDED(filter->QueryInterface(pfvr::probeId, (void **)&probe))) {
            pfvr::Snapshot stats;
            check(probe->ReadTimeline(&stats), "read timestamp observer");
            std::puts("Edition timestamp interface found");
            probe->Release();
        } else
            std::puts("Existing MPC-VR backend (no PTS probe)");
        filter->Release();
    }
    f->Release();
    require(unload() == S_OK, "adapter lifetime");
    FreeLibrary(dll);
    CoUninitialize();
    std::puts(argc == 3 ? "PASS: adapter, backend and input pin"
                        : "PASS: COM exports, factories and page only");
    return 0;
}
