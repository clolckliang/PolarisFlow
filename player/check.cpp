// Registration-free DirectShow contract test. Optionally connect the actual installed renderer.
#include "../renderer/ids.hpp"
#include "enum.hpp"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {
using namespace pfds;
void require(bool ok, const char *name) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", name);
        std::exit(1);
    }
}
void check(HRESULT hr, const char *name) {
    if (hr != S_OK) {
        std::fprintf(stderr, "FAIL: %s (HRESULT 0x%08lx)\n", name, static_cast<unsigned long>(hr));
        std::exit(1);
    }
}
struct Video {
    VIDEOINFOHEADER2 info{};
    AM_MEDIA_TYPE mt{};
    explicit Video(int pitch) {
        info.rcSource = {0, 0, 64, 32};
        info.rcTarget = info.rcSource;
        info.dwPictAspectRatioX = 2;
        info.dwPictAspectRatioY = 1;
        info.AvgTimePerFrame = 416667;
        auto &b = info.bmiHeader;
        b.biSize = sizeof(b);
        b.biWidth = pitch;
        b.biHeight = 32;
        b.biPlanes = 1;
        b.biBitCount = 12;
        b.biCompression = nv12.Data1;
        b.biSizeImage = pitch * 48;
        mt.majortype = MEDIATYPE_Video;
        mt.subtype = nv12;
        mt.formattype = FORMAT_VideoInfo2;
        mt.bFixedSizeSamples = TRUE;
        mt.lSampleSize = b.biSizeImage;
        mt.cbFormat = sizeof(info);
        mt.pbFormat = reinterpret_cast<BYTE *>(&info);
    }
};
class Tap final : public pfds::Unknown<IPin>, public IMemInputPin {
    ComPtr<IMemAllocator> allocator;
    Video padded{96};

  public:
    int frames = 0, eos = 0, segments = 0;
    bool flushing = false;
    std::array<Tick, 16> starts{}, stops{};
    std::array<int, 16> y{};
    ULONG STDMETHODCALLTYPE AddRef() override { return pfds::Unknown<IPin>::AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override { return pfds::Unknown<IPin>::Release(); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
        if (!out)
            return E_POINTER;
        if (id == IID_IMemInputPin) {
            *out = static_cast<IMemInputPin *>(this);
            AddRef();
            return S_OK;
        }
        return expose(id, IID_IPin, out);
    }
    HRESULT STDMETHODCALLTYPE Connect(IPin *, const AM_MEDIA_TYPE *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ReceiveConnection(IPin *from, const AM_MEDIA_TYPE *t) override {
        Format f;
        if (!parse(t, f) || f.duration != 166667)
            return VFW_E_TYPE_NOT_ACCEPTED;
        padded.info.AvgTimePerFrame = f.duration;
        return from->QueryAccept(&padded.mt);
    }
    HRESULT STDMETHODCALLTYPE Disconnect() override {
        allocator.Reset();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ConnectedTo(IPin **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ConnectionMediaType(AM_MEDIA_TYPE *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryPinInfo(PIN_INFO *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryDirection(PIN_DIRECTION *dir) override {
        *dir = PINDIR_INPUT;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryId(LPWSTR *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryAccept(const AM_MEDIA_TYPE *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE EnumMediaTypes(IEnumMediaTypes **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryInternalConnections(IPin **, ULONG *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE EndOfStream() override {
        ++eos;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE BeginFlush() override {
        flushing = true;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EndFlush() override {
        flushing = false;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE NewSegment(REFERENCE_TIME, REFERENCE_TIME, double) override {
        ++segments;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAllocator(IMemAllocator **out) override {
        auto hr = CoCreateInstance(CLSID_MemoryAllocator, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_IMemAllocator, reinterpret_cast<void **>(out));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE NotifyAllocator(IMemAllocator *a, BOOL) override {
        allocator = a;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAllocatorRequirements(ALLOCATOR_PROPERTIES *req) override {
        *req = {2, 96 * 48, 1, 0};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Receive(IMediaSample *sample) override {
        if (flushing || frames >= 16)
            return E_FAIL;
        BYTE *data = nullptr;
        check(sample->GetPointer(&data), "output storage");
        check(sample->GetTime(&starts[frames], &stops[frames]), "output time");
        require(sample->GetActualDataLength() == 96 * 48 && data[95] == 16 &&
                    data[96 * 32] == 110 && data[96 * 32 + 1] == 150 && data[96 * 32 + 88] == 128,
                "output pitch / UV plane");
        y[frames++] = data[0];
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ReceiveMultiple(IMediaSample **, long, long *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ReceiveCanBlock() override { return S_OK; }
    void prime() {
        // The renderer may attach a new media type to any sample it allocates.
        // Propose the same aligned media type at Connect in this harness.
        require(allocator.Get() != nullptr, "downstream allocator");
    }
    const AM_MEDIA_TYPE *type() { return &padded.mt; }
};
ComPtr<IBaseFilter> create(IClassFactory *factory) {
    ComPtr<IBaseFilter> f;
    check(factory->CreateInstance(nullptr, IID_IBaseFilter,
                                  reinterpret_cast<void **>(f.GetAddressOf())),
          "create filter");
    return f;
}
ComPtr<IPin> pin(IBaseFilter *f, LPCWSTR id) {
    ComPtr<IPin> p;
    check(f->FindPin(id, p.GetAddressOf()), "find pin");
    return p;
}
void exercise(IClassFactory *factory, bool renderer) {
    auto source = create(factory), f = create(factory);
    auto upstream = pin(source.Get(), L"Output"), in = pin(f.Get(), L"Input"),
         out = pin(f.Get(), L"Output");
    Video video(renderer ? 64 : 80);
    video.info.dwInterlaceFlags = AMINTERLACE_IsInterlaced;
    require(in->QueryAccept(&video.mt) == S_FALSE, "interlaced rejection");
    video.info.dwInterlaceFlags = 0;
    check(in->ReceiveConnection(upstream.Get(), &video.mt), "input NV12");
    ComPtr<IBaseFilter> backend;
    ComPtr<IPin> target;
    ComPtr<Tap> tap;
    if (renderer) {
        check(CoCreateInstance(pfvr::stockId, nullptr, CLSCTX_INPROC_SERVER, IID_IBaseFilter,
                               reinterpret_cast<void **>(backend.GetAddressOf())),
              "registered x64 MPC-VR");
        ComPtr<IEnumPins> pins;
        check(backend->EnumPins(pins.GetAddressOf()), "renderer pins");
        check(pins->Next(1, target.GetAddressOf(), nullptr), "renderer input");
        check(out->Connect(target.Get(), nullptr), "renderer NV12 connection");
    } else {
        tap.Attach(new Tap);
        target = static_cast<IPin *>(tap.Get());
        check(out->Connect(target.Get(), tap.Get()->type()), "output NV12");
        tap.Get()->prime();
        ComPtr<IMemInputPin> mem;
        check(in->QueryInterface(IID_IMemInputPin, reinterpret_cast<void **>(mem.GetAddressOf())),
              "input transport");
        ComPtr<IMemAllocator> alloc;
        check(mem->GetAllocator(alloc.GetAddressOf()), "input allocator");
        ALLOCATOR_PROPERTIES req{2, 80 * 48, 1, 0}, actual{};
        check(alloc->SetProperties(&req, &actual), "buffer request");
        check(mem->NotifyAllocator(alloc.Get(), FALSE), "input allocator notification");
        check(alloc->Commit(), "input commit");
        check(f->Pause(), "pause");
        check(in->NewSegment(0, 10000000, 1), "new segment");
        auto deliver = [&](int value, Tick start, Tick end, bool first) {
            ComPtr<IMediaSample> sample;
            check(alloc->GetBuffer(sample.GetAddressOf(), nullptr, nullptr, 0), "input sample");
            BYTE *bytes = nullptr;
            check(sample->GetPointer(&bytes), "input storage");
            std::memset(bytes, value, 80 * 32);
            for (int k = 80 * 32; k < 80 * 48; ++k)
                bytes[k] = (k % 2) ? 150 : 110;
            check(sample->SetActualDataLength(80 * 48), "input length");
            check(sample->SetTime(&start, &end), "input timestamps");
            check(sample->SetPreroll(FALSE), "input preroll");
            check(sample->SetDiscontinuity(first), "input discontinuity");
            return mem->Receive(sample.Get());
        };
        check(deliver(40, 0, 416667, true), "first frame");
        require(tap.Get()->frames == 1, "immediate first sample");
        check(f->Run(0), "run");
        check(deliver(46, 416667, 833333, false), "second frame");
        check(in->EndOfStream(), "finish");
        constexpr int values[] = {40, 42, 45, 46, 46};
        require(tap.Get()->frames == 5 && tap.Get()->eos == 1, "24 -> 60 frame count");
        for (int i = 0; i < 5; ++i)
            require(tap.Get()->starts[i] == (i * 10000000LL + 30) / 60 &&
                        tap.Get()->stops[i] == ((i + 1) * 10000000LL + 30) / 60 &&
                        tap.Get()->y[i] == values[i],
                    "sample timing and content");
        check(in->BeginFlush(), "begin flush");
        require(deliver(41, 0, 416667, true) == S_FALSE && tap.Get()->flushing,
                "reject during flush");
        check(in->EndFlush(), "end flush");
        check(in->NewSegment(10000000, 20000000, 1), "seek");
        check(deliver(44, 0, 416667, false), "post-seek frame");
        require(tap.Get()->frames == 6 && tap.Get()->y[5] == 44 && tap.Get()->starts[5] == 0 &&
                    tap.Get()->segments == 2,
                "stale history");
        check(in->NewSegment(0, 10000000, 2), "fast segment");
        check(deliver(42, 0, 416667, false), "fast passthrough");
        require(tap.Get()->frames == 7 && tap.Get()->stops[6] == 416667 && tap.Get()->y[6] == 42,
                "rate bypass");
        check(f->Stop(), "stop");
        check(alloc->Decommit(), "decommit");
    }
    check(out->Disconnect(), "disconnect output");
    check(target->Disconnect(), "disconnect sink");
    check(in->Disconnect(), "disconnect input");
}
} // namespace
int main(int argc, char **argv) {
    bool renderer = argc == 2 && std::string(argv[1]) == "--mpcvr";
    bool gpu = argc == 2 && std::string(argv[1]) == "--vulkan";
    if (argc != 1 && !renderer && !gpu)
        return 2;
#ifndef PF_VULKAN
    require(!gpu, "compiled without Vulkan");
#endif
    check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), "COM");
    require(SetEnvironmentVariableW(L"POLARISFLOW_MODE", gpu ? L"balanced" : L"blend") &&
                SetEnvironmentVariableW(L"POLARISFLOW_BACKEND", L"vulkan") &&
                SetEnvironmentVariableW(L"POLARISFLOW_TARGET", L"60"),
            "local options");
    wchar_t path[32768];
    auto len = GetModuleFileNameW(nullptr, path, 32768);
    require(len && len < 32768, "executable directory");
    std::wstring file(path, len);
    file.resize(file.find_last_of(L"\\/") + 1);
    file += L"PolarisFlowFRC.ax";
    auto dll = LoadLibraryExW(file.c_str(), nullptr,
                              LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll)
        std::fprintf(stderr, "LoadLibrary error %lu\n", GetLastError());
    require(dll != nullptr, "load PolarisFlowFRC.ax");
    auto get = reinterpret_cast<HRESULT(WINAPI *)(REFCLSID, REFIID, void **)>(
        GetProcAddress(dll, "DllGetClassObject"));
    auto unload = reinterpret_cast<HRESULT(WINAPI *)()>(GetProcAddress(dll, "DllCanUnloadNow"));
    require(get && unload, "exports");
    ComPtr<IClassFactory> factory;
    check(get(filterId, IID_IClassFactory, reinterpret_cast<void **>(factory.GetAddressOf())),
          "class factory");
    exercise(factory.Get(), renderer);
    factory.Reset();
    require(unload() == S_OK, "COM lifetime");
    FreeLibrary(dll);
    CoUninitialize();
    std::puts(renderer ? "PASS: connected to MPC-VR (no playback)"
              : gpu    ? "PASS: NV12, 2 -> 5, timestamps, flush and seek (Vulkan balanced)"
                       : "PASS: NV12, 2 -> 5, timestamps, flush and seek (blend)");
    return 0;
}
