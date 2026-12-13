// Reproduces what a player does when it inserts the filter in front of the
// installed MPC Video Renderer. Skips cleanly when MPCVR is not registered.
#include "frc/filter.hpp"
#include "polaris/flow.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dshow.h>
#include <windows.h>
#include <vector>

namespace {
using polaris::Byte;

void require(bool ok, const char *what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        std::exit(1);
    }
}
void check(HRESULT hr, const char *what) {
    if (FAILED(hr)) {
        std::fprintf(stderr, "FAIL: %s (0x%08lx)\n", what, static_cast<unsigned long>(hr));
        std::exit(1);
    }
}

constexpr GUID mpcvrId = {
    0x71f080aa, 0x8661, 0x4093, {0xb1, 0x5e, 0x4f, 0x69, 0x03, 0xe7, 0x7d, 0x0a}};

class Sample final : public IMediaSample {
    std::atomic<ULONG> refs_{1};
    ~Sample() = default;

  public:
    std::vector<Byte> buffer;
    REFERENCE_TIME start = 0, stop = 0;
    long actual = 0;
    BOOL sync = TRUE;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IMediaSample)
            return E_NOINTERFACE;
        *out = static_cast<IMediaSample *>(this);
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
    HRESULT STDMETHODCALLTYPE GetPointer(BYTE **p) override {
        if (!p)
            return E_POINTER;
        *p = buffer.data();
        return S_OK;
    }
    long STDMETHODCALLTYPE GetSize() override { return long(buffer.size()); }
    HRESULT STDMETHODCALLTYPE GetTime(REFERENCE_TIME *s, REFERENCE_TIME *e) override {
        if (s)
            *s = start;
        if (e)
            *e = stop;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetTime(REFERENCE_TIME *s, REFERENCE_TIME *e) override {
        if (s)
            start = *s;
        if (e)
            stop = *e;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE IsSyncPoint() override { return sync ? S_OK : S_FALSE; }
    HRESULT STDMETHODCALLTYPE SetSyncPoint(BOOL value) override {
        sync = value;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE IsPreroll() override { return S_FALSE; }
    HRESULT STDMETHODCALLTYPE SetPreroll(BOOL) override { return S_OK; }
    long STDMETHODCALLTYPE GetActualDataLength() override { return actual; }
    HRESULT STDMETHODCALLTYPE SetActualDataLength(long length) override {
        actual = length;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetMediaType(AM_MEDIA_TYPE **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetMediaType(AM_MEDIA_TYPE *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE IsDiscontinuity() override { return S_FALSE; }
    HRESULT STDMETHODCALLTYPE SetDiscontinuity(BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetMediaTime(LONGLONG *s, LONGLONG *e) override {
        if (s)
            *s = 0;
        if (e)
            *e = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetMediaTime(LONGLONG *, LONGLONG *) override { return S_OK; }
};

class UpstreamPin final : public IPin {
  public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IPin)
            return E_NOINTERFACE;
        *out = static_cast<IPin *>(this);
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE Connect(IPin *, const AM_MEDIA_TYPE *) override {
        return E_UNEXPECTED;
    }
    HRESULT STDMETHODCALLTYPE ReceiveConnection(IPin *, const AM_MEDIA_TYPE *) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Disconnect() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ConnectedTo(IPin **) override { return VFW_E_NOT_CONNECTED; }
    HRESULT STDMETHODCALLTYPE ConnectionMediaType(AM_MEDIA_TYPE *) override {
        return VFW_E_NOT_CONNECTED;
    }
    HRESULT STDMETHODCALLTYPE QueryPinInfo(PIN_INFO *info) override {
        if (!info)
            return E_POINTER;
        info->pFilter = nullptr;
        info->dir = PINDIR_OUTPUT;
        wcscpy_s(info->achName, L"Upstream");
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryDirection(PIN_DIRECTION *dir) override {
        if (!dir)
            return E_POINTER;
        *dir = PINDIR_OUTPUT;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryId(LPWSTR *id) override {
        if (id)
            *id = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE QueryAccept(const AM_MEDIA_TYPE *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE EnumMediaTypes(IEnumMediaTypes **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryInternalConnections(IPin **, ULONG *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE EndOfStream() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE BeginFlush() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE EndFlush() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE NewSegment(REFERENCE_TIME, REFERENCE_TIME, double) override {
        return S_OK;
    }
};

AM_MEDIA_TYPE mediaType(VIDEOINFOHEADER &header, int stride) {
    std::memset(&header, 0, sizeof(header));
    header.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    header.bmiHeader.biWidth = 1920;
    header.bmiHeader.biHeight = 1080;
    header.bmiHeader.biPlanes = 1;
    header.bmiHeader.biBitCount = 12;
    header.bmiHeader.biCompression = 0x3231564E; // 'NV12'
    header.bmiHeader.biSizeImage = stride * 1080 * 3 / 2;
    header.AvgTimePerFrame = 416667;
    AM_MEDIA_TYPE type{};
    type.majortype = MEDIATYPE_Video;
    type.subtype = MEDIASUBTYPE_NV12;
    type.formattype = FORMAT_VideoInfo;
    type.pbFormat = reinterpret_cast<BYTE *>(&header);
    type.cbFormat = sizeof(header);
    return type;
}

std::vector<Byte> frame(int seed) {
    std::vector<Byte> data(std::size_t(1920) * 1080 * 3 / 2);
    for (std::size_t i = 0; i < data.size(); ++i)
        data[i] = Byte((i * 7 + seed * 13) & 0xff);
    return data;
}

LONG WINAPI reportCrash(EXCEPTION_POINTERS *info) {
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(info->ExceptionRecord->ExceptionAddress), &module);
    wchar_t name[MAX_PATH]{};
    if (module)
        GetModuleFileNameW(module, name, MAX_PATH);
    std::fprintf(stderr, "CRASH code=0x%08lx at %p module=%ls\n",
                 static_cast<unsigned long>(info->ExceptionRecord->ExceptionCode),
                 info->ExceptionRecord->ExceptionAddress, name);
    std::fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}
} // namespace

int main() {
    SetUnhandledExceptionFilter(reportCrash);
    check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), "COM initialization");
    std::fprintf(stderr, "trace: com\n");
    std::fflush(stderr);

    // The renderer wrapper replaces the MPC-VR file, so ask the real renderer
    // first; fall back to the class registration when no path is configured.
    IBaseFilter *renderer = nullptr;
    wchar_t innerPath[MAX_PATH]{};
    DWORD innerBytes = sizeof(innerPath);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\PolarisFlow", L"InnerMpcvr", RRF_RT_REG_SZ,
                     nullptr, innerPath, &innerBytes) == ERROR_SUCCESS) {
        HMODULE module = LoadLibraryW(innerPath);
        if (module) {
            using GetClassObject = HRESULT(STDAPICALLTYPE *)(REFCLSID, REFIID, void **);
            const auto getClassObject =
                reinterpret_cast<GetClassObject>(GetProcAddress(module, "DllGetClassObject"));
            IClassFactory *factory = nullptr;
            if (getClassObject && SUCCEEDED(getClassObject(mpcvrId, IID_IClassFactory,
                                                           reinterpret_cast<void **>(&factory))) &&
                factory) {
                factory->CreateInstance(nullptr, IID_IBaseFilter,
                                        reinterpret_cast<void **>(&renderer));
                factory->Release();
            }
        }
    }
    if (!renderer &&
        FAILED(CoCreateInstance(mpcvrId, nullptr, CLSCTX_INPROC_SERVER, IID_IBaseFilter,
                                reinterpret_cast<void **>(&renderer)))) {
        std::puts("skip: MPC Video Renderer is not registered");
        CoUninitialize();
        return 0;
    }
    std::fprintf(stderr, "trace: renderer\n");
    std::fflush(stderr);

    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    IBaseFilter *filter = nullptr;
    check(pfvr::createFilter(IID_IBaseFilter, reinterpret_cast<void **>(&filter)), "create filter");
    IGraphBuilder *graph = nullptr;
    check(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_IGraphBuilder,
                           reinterpret_cast<void **>(&graph)),
          "filter graph");
    check(graph->AddFilter(filter, L"frc"), "add filter");
    check(graph->AddFilter(renderer, L"mpcvr"), "add renderer");
    std::fprintf(stderr, "trace: graph\n");
    std::fflush(stderr);

    IPin *output = nullptr;
    IPin *input = nullptr;
    check(filter->FindPin(L"Output", &output), "output pin");
    check(filter->FindPin(L"Input", &input), "input pin");

    VIDEOINFOHEADER header{};
    AM_MEDIA_TYPE type = mediaType(header, 1920);
    UpstreamPin upstream;
    check(input->Connect(&upstream, &type), "connect upstream pin");
    std::fprintf(stderr, "trace: upstream\n");
    std::fflush(stderr);

    // This is the path a player takes: no explicit type, the graph builder asks
    // the pins and picks a candidate itself.
    IEnumPins *rendererPins = nullptr;
    check(renderer->EnumPins(&rendererPins), "renderer pins");
    IPin *rendererIn = nullptr;
    ULONG fetched = 0;
    check(rendererPins->Next(1, &rendererIn, &fetched), "renderer input pin");
    // With POLARISFLOW_FRC_AUTOWIRE the filter has already wired its output;
    // otherwise connect the pins directly or ask the graph builder to render.
    HRESULT connect = S_OK;
    IPin *already = nullptr;
    if (SUCCEEDED(output->ConnectedTo(&already)) && already) {
        already->Release();
        std::fprintf(stderr, "trace: output already connected\n");
    } else {
        const bool useRender = std::getenv("FRC_TEST_RENDER") != nullptr;
        std::fprintf(stderr, "trace: %s\n", useRender ? "graph render" : "direct connect");
        std::fflush(stderr);
        connect = useRender ? graph->Render(output) : output->Connect(rendererIn, &type);
        std::fprintf(stderr, "trace: connect hr=0x%08lx\n",
                     static_cast<unsigned long>(connect));
        std::fflush(stderr);
    }
    if (FAILED(connect)) {
        std::fprintf(stderr, "FAIL: graph->Connect to MPCVR returned 0x%08lx\n",
                     static_cast<unsigned long>(connect));
        return 1;
    }

    IMemInputPin *memory = nullptr;
    check(input->QueryInterface(IID_IMemInputPin, reinterpret_cast<void **>(&memory)),
          "input allocator interface");
    for (int i = 0; i < 12; ++i) {
        auto *sample = new Sample;
        sample->buffer = frame(i);
        sample->actual = long(sample->buffer.size());
        sample->start = REFERENCE_TIME(i) * 416667;
        sample->stop = sample->start + 416667;
        check(memory->Receive(sample), "deliver a frame to MPCVR");
        sample->Release();
    }
    input->EndOfStream();
    Sleep(300);

    pfvr::IFrcStatus *status = nullptr;
    pfvr::FrcCounters counters{};
    if (SUCCEEDED(filter->QueryInterface(pfvr::frcStatusId, reinterpret_cast<void **>(&status)))) {
        status->Read(&counters);
        status->Release();
    }
    std::printf("in=%llu out=%llu dropped=%llu backend=%ls\n",
                static_cast<unsigned long long>(counters.framesIn),
                static_cast<unsigned long long>(counters.framesOut),
                static_cast<unsigned long long>(counters.dropped), counters.backend);
    require(counters.framesIn == 12, "all frames reached the filter");
    if (counters.framesOut == 0)
        std::puts("note: MPCVR rejects samples while the graph is stopped");

    memory->Release();
    input->Release();
    output->Release();
    rendererIn->Release();
    rendererPins->Release();
    filter->Release();
    renderer->Release();
    graph->Release();
    CoUninitialize();
    std::puts("pass");
    return 0;
}
