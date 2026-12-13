// Renderer-mode checks: one input pin, MPC-VR hosted internally, frames pumped.
#include "frc/filter.hpp"
#include "polaris/flow.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dshow.h>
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

class Sample final : public IMediaSample {
    std::atomic<ULONG> refs_{1};
    ~Sample() = default;

  public:
    std::vector<Byte> buffer;
    REFERENCE_TIME start = 0, stop = 0;
    long actual = 0;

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
    HRESULT STDMETHODCALLTYPE IsSyncPoint() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetSyncPoint(BOOL) override { return S_OK; }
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

AM_MEDIA_TYPE mediaType(VIDEOINFOHEADER &header) {
    std::memset(&header, 0, sizeof(header));
    header.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    header.bmiHeader.biWidth = 320;
    header.bmiHeader.biHeight = 180;
    header.bmiHeader.biPlanes = 1;
    header.bmiHeader.biBitCount = 12;
    header.bmiHeader.biCompression = 0x3231564E;
    header.bmiHeader.biSizeImage = 320 * 180 * 3 / 2;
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
    std::vector<Byte> data(std::size_t(320) * 180 * 3 / 2);
    for (std::size_t i = 0; i < data.size(); ++i)
        data[i] = Byte((i * 7 + seed * 13) & 0xff);
    return data;
}
} // namespace

int main() {
    check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), "COM initialization");
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    _putenv_s("POLARISFLOW_OSD", "1");

    IBaseFilter *filter = nullptr;
    check(pfvr::createFilter(IID_IBaseFilter, reinterpret_cast<void **>(&filter)), "create filter");

    // Renderer semantics: exactly one pin, and it is an input.
    IEnumPins *pins = nullptr;
    check(filter->EnumPins(&pins), "enumerate pins");
    IPin *first = nullptr;
    IPin *second = nullptr;
    ULONG got = 0;
    const HRESULT more = pins->Next(2, &first, &got);
    require(got == 1, "renderer exposes exactly one pin");
    require(more == S_FALSE, "enumeration ends after the input pin");
    PIN_DIRECTION direction{};
    check(first->QueryDirection(&direction), "pin direction");
    require(direction == PINDIR_INPUT, "the only pin receives frames");
    (void)second;
    pins->Release();

    VIDEOINFOHEADER header{};
    AM_MEDIA_TYPE type = mediaType(header);
    UpstreamPin upstream;
    check(first->Connect(&upstream, &type), "connect fake upstream");

    IMemInputPin *memory = nullptr;
    check(first->QueryInterface(IID_IMemInputPin, reinterpret_cast<void **>(&memory)),
          "input allocator interface");
    for (int i = 0; i < 12; ++i) {
        auto *sample = new Sample;
        sample->buffer = frame(i);
        sample->actual = long(sample->buffer.size());
        sample->start = REFERENCE_TIME(i) * 416667;
        sample->stop = sample->start + 416667;
        check(memory->Receive(sample), "deliver a frame to the renderer");
        sample->Release();
    }

    pfvr::IFrcStatus *status = nullptr;
    pfvr::FrcCounters counters{};
    if (SUCCEEDED(filter->QueryInterface(pfvr::frcStatusId, reinterpret_cast<void **>(&status)))) {
        status->Read(&counters);
        status->Release();
    }
    std::printf("pins=1 in=%llu out=%llu dropped=%llu backend=%ls\n",
                static_cast<unsigned long long>(counters.framesIn),
                static_cast<unsigned long long>(counters.framesOut),
                static_cast<unsigned long long>(counters.dropped), counters.backend);
    require(counters.framesIn == 12, "all frames reached the renderer");
    // A standalone MPC-VR rejects samples until its clock runs; what matters
    // here is that the pipeline produced frames and tried to hand them over.
    require(counters.framesOut + counters.dropped > 0, "frames were handed to MPC-VR");
    if (counters.framesOut == 0)
        std::puts("note: MPC-VR rejects samples while it is not running");

    // OSD-01: the renderer build exposes the versioned snapshot too.
    pfvr::IFrcSnapshot *snapshot = nullptr;
    check(filter->QueryInterface(pfvr::frcSnapshotId, reinterpret_cast<void **>(&snapshot)),
          "renderer snapshot interface");
    require(snapshot != nullptr, "renderer snapshot interface available");
    pfvr::FrcSnapshotV1 data{};
    data.size = 0;
    const HRESULT snapshotHr = snapshot->Read(&data);
    snapshot->Release();
    check(snapshotHr, "read renderer snapshot");
    require(data.version == 2, "snapshot version is 2");
    require((data.valid & pfvr::frcValidCounters) != 0, "snapshot counters valid");
    require((data.valid & pfvr::frcValidPath) != 0, "snapshot path valid");
    require(data.path == pfvr::frcPathInterpolated, "renderer reports interpolation");
    require(data.framesIn == 12, "renderer snapshot sees all frames");
    require(data.width == 320 && data.height == 180, "renderer snapshot resolution");
    require(data.backend[0] != 0, "renderer snapshot backend");
    require((data.valid & pfvr::frcValidAudioVideo) == 0, "audio/video offset stays unknown");
    std::printf("snapshot path=%u bits=%u drawn=%llu late_samples=%llu\n", data.path, data.bits,
                static_cast<unsigned long long>(data.framesDrawn),
                static_cast<unsigned long long>(data.lateSamples));

    // OSD-02: the overlay lives on its own thread with the expected styles.
    Sleep(300);
    HWND overlayWindow = FindWindowW(L"PolarisFlowOsdOverlay", nullptr);
    require(overlayWindow != nullptr, "OSD overlay window exists");
    const LONG_PTR overlayStyle = GetWindowLongPtrW(overlayWindow, GWL_EXSTYLE);
    require((overlayStyle & WS_EX_LAYERED) != 0, "OSD overlay is layered");
    require((overlayStyle & WS_EX_TRANSPARENT) != 0, "OSD overlay is click-through");
    require((overlayStyle & WS_EX_NOACTIVATE) != 0, "OSD overlay does not activate");
    require(GetForegroundWindow() != overlayWindow, "OSD overlay does not steal focus");

    pfvr::IFrcControl *control = nullptr;
    check(filter->QueryInterface(pfvr::frcControlId, reinterpret_cast<void **>(&control)),
          "renderer control interface");
    pfvr::FrcOsdStateV1 osdState{};
    osdState.size = 0;
    check(control->GetOsdState(&osdState), "renderer OSD state");
    require(osdState.enabled == 1 && osdState.hotkey[0] != 0,
            "renderer reports OSD enabled with a hotkey");
    control->Release();

    memory->Release();
    first->Release();
    check(filter->Stop(), "stop the renderer filter");
    filter->Release();
    Sleep(300);
    require(FindWindowW(L"PolarisFlowOsdOverlay", nullptr) == nullptr,
            "OSD overlay window is destroyed with the filter");
    CoUninitialize();
    std::puts("pass");
    return 0;
}
