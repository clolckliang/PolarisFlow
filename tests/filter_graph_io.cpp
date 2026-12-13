// Drives the filter through a real DirectShow graph: fake upstream pin -> filter ->
// recording sink. Covers connection, allocator negotiation, delivery, flush and EOS.
#include "frc/filter.hpp"
#include "frc/control_channel.hpp"
#include "frc/instance_registry.hpp"
#include "frc/page_draft.hpp"
#include "frc/timing.hpp"
#include "ids.hpp"
#include "polaris/flow.hpp"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <dshow.h>
#include <future>
#include <new>
#include <sstream>
#include <string>
#include <thread>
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

void clearDirectory(const wchar_t *path) {
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((std::wstring(path) + L"\\*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                DeleteFileW((std::wstring(path) + L"\\" + data.cFileName).c_str());
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    RemoveDirectoryW(path);
}

struct Record {
    REFERENCE_TIME start = 0;
    REFERENCE_TIME stop = 0;
    bool preroll = false;
    bool discontinuity = false;
    std::vector<Byte> data;
};

struct Recorder {
    std::vector<Record> records;
    bool eos = false;
    void clear() {
        records.clear();
        eos = false;
    }
};

class Sample final : public IMediaSample {
    std::atomic<ULONG> refs_{1};
    ~Sample() = default;

  public:
    std::vector<Byte> buffer;
    REFERENCE_TIME start = 0, stop = 0;
    long actual = 0;
    BOOL sync = TRUE, preroll = FALSE, discontinuity = FALSE;
    bool hasTime = true;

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
    HRESULT STDMETHODCALLTYPE GetPointer(BYTE **pointer) override {
        if (!pointer)
            return E_POINTER;
        *pointer = buffer.data();
        return S_OK;
    }
    long STDMETHODCALLTYPE GetSize() override { return long(buffer.size()); }
    HRESULT STDMETHODCALLTYPE GetTime(REFERENCE_TIME *s, REFERENCE_TIME *e) override {
        if (!hasTime)
            return VFW_E_MEDIA_TIME_NOT_SET;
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
    HRESULT STDMETHODCALLTYPE IsPreroll() override { return preroll ? S_OK : S_FALSE; }
    HRESULT STDMETHODCALLTYPE SetPreroll(BOOL value) override {
        preroll = value;
        return S_OK;
    }
    long STDMETHODCALLTYPE GetActualDataLength() override { return actual; }
    HRESULT STDMETHODCALLTYPE SetActualDataLength(long length) override {
        actual = length;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetMediaType(AM_MEDIA_TYPE **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetMediaType(AM_MEDIA_TYPE *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE IsDiscontinuity() override { return discontinuity ? S_OK : S_FALSE; }
    HRESULT STDMETHODCALLTYPE SetDiscontinuity(BOOL value) override {
        discontinuity = value;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetMediaTime(LONGLONG *s, LONGLONG *e) override {
        if (s)
            *s = 0;
        if (e)
            *e = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetMediaTime(LONGLONG *, LONGLONG *) override { return S_OK; }
};

class Allocator final : public IMemAllocator {
    std::atomic<ULONG> refs_{1};
    ALLOCATOR_PROPERTIES props_{2, 320 * 180 * 3 / 2, 1, 0};
    ~Allocator() = default;

  public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IMemAllocator)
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
    HRESULT STDMETHODCALLTYPE SetProperties(ALLOCATOR_PROPERTIES *in,
                                            ALLOCATOR_PROPERTIES *out) override {
        if (!in)
            return E_POINTER;
        props_ = *in;
        if (props_.cbBuffer <= 0)
            return E_INVALIDARG;
        if (out)
            *out = props_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetProperties(ALLOCATOR_PROPERTIES *out) override {
        if (!out)
            return E_POINTER;
        *out = props_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Commit() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Decommit() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetBuffer(IMediaSample **out, REFERENCE_TIME *,
                                        REFERENCE_TIME *, DWORD) override {
        if (!out)
            return E_POINTER;
        auto *sample = new Sample;
        sample->buffer.resize(std::size_t(props_.cbBuffer));
        sample->actual = props_.cbBuffer;
        *out = sample;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ReleaseBuffer(IMediaSample *sample) override {
        if (sample)
            sample->Release();
        return S_OK;
    }
};

class SinkPin final : public IPin, public IMemInputPin {
    std::atomic<ULONG> refs_{1};
    Recorder *recorder_;
    IBaseFilter *owner_ = nullptr;
    Allocator *allocator_ = nullptr;
    IPin *peer_ = nullptr;
    HANDLE entered_ = nullptr;
    HANDLE release_ = nullptr;
    ~SinkPin() {
        if (allocator_)
            allocator_->Release();
        if (peer_)
            peer_->Release();
    }

  public:
    explicit SinkPin(Recorder *recorder) : recorder_(recorder) {}
    void setOwner(IBaseFilter *owner) { owner_ = owner; }
    std::atomic<int> blockAt{-1};
    std::atomic<int> rejectAt{-1};
    std::atomic<int> receiveCalls{0};
    void setBarrier(HANDLE entered, HANDLE release) {
        entered_ = entered;
        release_ = release;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        auto left = --refs_;
        if (!left)
            delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (iid == IID_IUnknown || iid == IID_IPin)
            *out = static_cast<IPin *>(this);
        else if (iid == IID_IMemInputPin)
            *out = static_cast<IMemInputPin *>(this);
        else
            return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Connect(IPin *other, const AM_MEDIA_TYPE *type) override {
        return other ? other->ReceiveConnection(this, type) : E_POINTER;
    }
    HRESULT STDMETHODCALLTYPE ReceiveConnection(IPin *other, const AM_MEDIA_TYPE *) override {
        if (!other)
            return E_POINTER;
        if (peer_)
            return VFW_E_ALREADY_CONNECTED;
        peer_ = other;
        peer_->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Disconnect() override {
        if (peer_) {
            peer_->Release();
            peer_ = nullptr;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ConnectedTo(IPin **pin) override {
        if (!pin)
            return E_POINTER;
        if (!peer_)
            return VFW_E_NOT_CONNECTED;
        *pin = peer_;
        peer_->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ConnectionMediaType(AM_MEDIA_TYPE *) override {
        return VFW_E_NOT_CONNECTED;
    }
    HRESULT STDMETHODCALLTYPE QueryPinInfo(PIN_INFO *info) override {
        if (!info)
            return E_POINTER;
        info->pFilter = owner_;
        if (owner_)
            owner_->AddRef();
        info->dir = PINDIR_INPUT;
        wcscpy_s(info->achName, L"Sink");
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryDirection(PIN_DIRECTION *dir) override {
        if (!dir)
            return E_POINTER;
        *dir = PINDIR_INPUT;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryId(LPWSTR *id) override {
        if (!id)
            return E_POINTER;
        auto *text = static_cast<wchar_t *>(CoTaskMemAlloc(sizeof(L"Sink")));
        if (!text)
            return E_OUTOFMEMORY;
        wcscpy_s(text, 5, L"Sink");
        *id = text;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryAccept(const AM_MEDIA_TYPE *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE EnumMediaTypes(IEnumMediaTypes **out) override {
        if (out)
            *out = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE QueryInternalConnections(IPin **, ULONG *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE EndOfStream() override {
        recorder_->eos = true;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE BeginFlush() override {
        if (release_)
            SetEvent(release_);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EndFlush() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE NewSegment(REFERENCE_TIME, REFERENCE_TIME, double) override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetAllocator(IMemAllocator **out) override {
        if (!out)
            return E_POINTER;
        if (!allocator_)
            allocator_ = new Allocator;
        allocator_->AddRef();
        *out = allocator_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE NotifyAllocator(IMemAllocator *, BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetAllocatorRequirements(ALLOCATOR_PROPERTIES *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Receive(IMediaSample *sample) override {
        if (!sample)
            return E_POINTER;
        const int call = receiveCalls.fetch_add(1);
        if (entered_ && call == blockAt.load()) {
            SetEvent(entered_);
            WaitForSingleObject(release_, 5000);
        }
        if (call == rejectAt.load())
            return S_FALSE;
        Record record;
        sample->GetTime(&record.start, &record.stop);
        record.preroll = sample->IsPreroll() == S_OK;
        record.discontinuity = sample->IsDiscontinuity() == S_OK;
        BYTE *data = nullptr;
        sample->GetPointer(&data);
        const long length = sample->GetActualDataLength();
        if (data && length > 0)
            record.data.assign(data, data + length);
        recorder_->records.push_back(std::move(record));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ReceiveMultiple(IMediaSample **samples, long count,
                                              long *processed) override {
        long done = 0;
        while (done < count && SUCCEEDED(Receive(samples[done])))
            ++done;
        if (processed)
            *processed = done;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ReceiveCanBlock() override { return S_FALSE; }
};

// Minimal upstream pin: the graph only needs it to accept the connection.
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

class PinEnum final : public IEnumPins {
    std::atomic<ULONG> refs_{1};
    IPin *pin_;
    ULONG index_ = 0;
    ~PinEnum() = default;

  public:
    explicit PinEnum(IPin *pin) : pin_(pin) { pin_->AddRef(); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IEnumPins)
            return E_NOINTERFACE;
        *out = this;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        auto left = --refs_;
        if (!left) {
            pin_->Release();
            delete this;
        }
        return left;
    }
    HRESULT STDMETHODCALLTYPE Next(ULONG count, IPin **pins, ULONG *fetched) override {
        if (!pins)
            return E_POINTER;
        ULONG done = 0;
        if (index_ == 0 && count > 0) {
            pins[0] = pin_;
            pin_->AddRef();
            index_ = 1;
            done = 1;
        }
        if (fetched)
            *fetched = done;
        return done == count ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG count) override {
        index_ = index_ + count > 1 ? 1 : index_ + count;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Reset() override {
        index_ = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(IEnumPins **out) override {
        if (!out)
            return E_POINTER;
        auto *copy = new PinEnum(pin_);
        copy->index_ = index_;
        *out = copy;
        return S_OK;
    }
};

class SinkFilter final : public IBaseFilter {
    std::atomic<ULONG> refs_{1};
    SinkPin *pin_;
    FILTER_STATE state_ = State_Stopped;
    IFilterGraph *graph_ = nullptr;
    ~SinkFilter() { pin_->Release(); }

  public:
    explicit SinkFilter(Recorder *recorder) : pin_(new SinkPin(recorder)) {
        pin_->setOwner(this);
    }
    SinkPin *pin() { return pin_; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IBaseFilter && iid != IID_IMediaFilter &&
            iid != IID_IPersist)
            return E_NOINTERFACE;
        *out = static_cast<IBaseFilter *>(this);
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
    HRESULT STDMETHODCALLTYPE GetClassID(CLSID *cls) override {
        if (!cls)
            return E_POINTER;
        static const GUID sinkId = {
            0x5b0f2c11, 0x8d44, 0x4a2b, {0x9e, 0x17, 0x6c, 0x33, 0x2a, 0x58, 0x0d, 0x71}};
        *cls = sinkId;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Stop() override {
        state_ = State_Stopped;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Pause() override {
        state_ = State_Paused;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Run(REFERENCE_TIME) override {
        state_ = State_Running;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetState(DWORD, FILTER_STATE *state) override {
        if (!state)
            return E_POINTER;
        *state = state_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSyncSource(IReferenceClock *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetSyncSource(IReferenceClock **clock) override {
        if (clock)
            *clock = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumPins(IEnumPins **out) override {
        if (!out)
            return E_POINTER;
        *out = new PinEnum(pin_);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE FindPin(LPCWSTR id, IPin **pin) override {
        if (!id || !pin)
            return E_POINTER;
        if (wcscmp(id, L"In"))
            return VFW_E_NOT_FOUND;
        *pin = pin_;
        pin_->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryFilterInfo(FILTER_INFO *info) override {
        if (!info)
            return E_POINTER;
        info->pGraph = graph_;
        if (graph_)
            graph_->AddRef();
        wcscpy_s(info->achName, L"Sink");
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE JoinFilterGraph(IFilterGraph *graph, LPCWSTR) override {
        graph_ = graph;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryVendorInfo(LPWSTR *info) override {
        if (info)
            *info = nullptr;
        return E_NOTIMPL;
    }
};

std::vector<Byte> frame(int seed) {
    const int width = 320, height = 180;
    std::vector<Byte> out(std::size_t(width) * height * 3 / 2);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            out[std::size_t(y) * width + x] =
                Byte((x * 3 + y * 5 + seed * 17 + (x / 8) * (y / 8)) & 0xff);
    for (std::size_t i = std::size_t(width) * height; i < out.size(); ++i)
        out[i] = Byte(128 + ((i + seed) & 15));
    return out;
}

// P010 packs the same 4:2:0 layout into two bytes per sample.
std::vector<Byte> wideFrame(int seed) {
    const auto base = frame(seed);
    std::vector<Byte> out(base.size() * 2);
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = Byte((i * 11 + seed * 29) & 0xff);
    return out;
}

AM_MEDIA_TYPE mediaType(VIDEOINFOHEADER &header, REFERENCE_TIME average = 416667,
                        int stride = 0, const GUID &subtype = MEDIASUBTYPE_NV12, int bpp = 1) {
    std::memset(&header, 0, sizeof(header));
    header.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    header.bmiHeader.biWidth = 320;
    header.bmiHeader.biHeight = 180;
    header.bmiHeader.biPlanes = 1;
    header.bmiHeader.biBitCount = WORD(bpp == 1 ? 12 : 16);
    header.bmiHeader.biCompression = bpp == 1 ? 0x3231564E : 0x30313050; // NV12 / P010
    header.bmiHeader.biSizeImage = (stride ? stride : 320 * bpp) * 180 * 3 / 2;
    header.AvgTimePerFrame = average;
    AM_MEDIA_TYPE type{};
    type.majortype = MEDIATYPE_Video;
    type.subtype = subtype;
    type.formattype = FORMAT_VideoInfo;
    type.pbFormat = reinterpret_cast<BYTE *>(&header);
    type.cbFormat = sizeof(header);
    return type;
}

// Builds one graph, pushes `count` frames and returns what the sink saw.
Recorder runGraph(int count, bool passthrough, bool flushAfter,
                  pfvr::FrcCounters *counters = nullptr, REFERENCE_TIME average = 416667,
                  int stride = 0, REFERENCE_TIME offset = 0,
                  const GUID &subtype = MEDIASUBTYPE_NV12, int bpp = 1) {
    Recorder recorder;
    IGraphBuilder *graph = nullptr;
    check(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_IGraphBuilder,
                           reinterpret_cast<void **>(&graph)),
          "filter graph");
    IBaseFilter *filter = nullptr;
    check(pfvr::createFilter(IID_IBaseFilter, reinterpret_cast<void **>(&filter)), "create filter");
    auto *sink = new SinkFilter(&recorder);
    check(graph->AddFilter(filter, L"frc"), "add filter");
    check(graph->AddFilter(sink, L"sink"), "add sink");

    VIDEOINFOHEADER header{};
    AM_MEDIA_TYPE type = mediaType(header, average, stride, subtype, bpp);
    IPin *output = nullptr;
    IPin *input = nullptr;
    IPin *sinkPin = nullptr;
    check(filter->FindPin(L"Output", &output), "output pin");
    check(filter->FindPin(L"Input", &input), "input pin");
    check(sink->FindPin(L"In", &sinkPin), "sink pin");
    check(graph->ConnectDirect(output, sinkPin, &type), "connect filter to sink");

    // The graph builder may ask the output pin for candidate types.
    IEnumMediaTypes *types = nullptr;
    check(output->EnumMediaTypes(&types), "enumerate output types");
    AM_MEDIA_TYPE *candidate = nullptr;
    ULONG fetchedTypes = 0;
    require(types->Next(1, &candidate, &fetchedTypes) == S_OK && fetchedTypes == 1,
            "output enumerates the negotiated type");
    require(candidate->subtype == type.subtype, "enumerated type matches the negotiated one");
    if (candidate->pbFormat)
        CoTaskMemFree(candidate->pbFormat);
    CoTaskMemFree(candidate);
    types->Release();

    UpstreamPin upstream;
    check(input->Connect(&upstream, &type), "connect upstream pin");
    IMemInputPin *memory = nullptr;
    check(input->QueryInterface(IID_IMemInputPin, reinterpret_cast<void **>(&memory)),
          "input pin allocator interface");

    const auto push = [&](int index) {
        auto *sample = new Sample;
        sample->buffer = bpp == 1 ? frame(index) : wideFrame(index);
        if (bpp == 1 && stride > 320) {
            // Pad luma and chroma rows the way a hardware decoder does.
            std::vector<Byte> padded(std::size_t(stride) * 180 * 3 / 2);
            for (int y = 0; y < 180; ++y)
                std::memcpy(padded.data() + std::size_t(y) * stride,
                            sample->buffer.data() + std::size_t(y) * 320, 320);
            const Byte *uv = sample->buffer.data() + std::size_t(320) * 180;
            Byte *targetUV = padded.data() + std::size_t(stride) * 180;
            for (int y = 0; y < 90; ++y)
                std::memcpy(targetUV + std::size_t(y) * stride, uv + std::size_t(y) * 320, 320);
            sample->buffer = std::move(padded);
        }
        sample->actual = long(sample->buffer.size());
        sample->start = offset + REFERENCE_TIME(index) * 416667;
        sample->stop = sample->start + 416667;
        check(memory->Receive(sample), "deliver a frame");
        sample->Release();
    };
    if (passthrough) {
        for (int i = 0; i < count; ++i)
            push(i);
    } else if (flushAfter) {
        for (int i = 0; i < 3; ++i)
            push(i);
        check(input->BeginFlush(), "begin flush");
        check(input->EndFlush(), "end flush");
        recorder.clear();
        for (int i = 0; i < 3; ++i)
            push(i);
    } else {
        for (int i = 0; i < count; ++i)
            push(i);
    }
    check(input->EndOfStream(), "end of stream");

    if (counters) {
        pfvr::IFrcStatus *status = nullptr;
        if (SUCCEEDED(filter->QueryInterface(pfvr::frcStatusId,
                                             reinterpret_cast<void **>(&status)))) {
            status->Read(counters);
            status->Release();
        }
    }
    memory->Release();
    input->Release();
    output->Release();
    sinkPin->Release();
    filter->Release();
    sink->Release();
    graph->Release();
    return recorder;
}

std::vector<Byte> unpack(const std::vector<Byte> &padded, int stride) {
    std::vector<Byte> packed(std::size_t(320) * 180 * 3 / 2);
    for (int y = 0; y < 180; ++y)
        std::memcpy(packed.data() + std::size_t(y) * 320,
                    padded.data() + std::size_t(y) * stride, 320);
    const Byte *uv = padded.data() + std::size_t(stride) * 180;
    Byte *targetUV = packed.data() + std::size_t(320) * 180;
    for (int y = 0; y < 90; ++y)
        std::memcpy(targetUV + std::size_t(y) * 320, uv + std::size_t(y) * stride, 320);
    return packed;
}

void passthroughGraph() {
    _putenv_s("POLARISFLOW_FRC", "");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    pfvr::FrcCounters counters{};
    const auto recorder = runGraph(5, true, false, &counters);
    require(recorder.records.size() == 5, "passthrough forwards every frame");
    require(counters.interpolation == 0, "passthrough reports interpolation off");
    require(counters.framesIn == 5 && counters.framesOut == 5 && counters.dropped == 0,
            "passthrough counters");
    for (std::size_t i = 0; i < recorder.records.size(); ++i) {
        require(recorder.records[i].start == REFERENCE_TIME(i) * 416667,
                "passthrough keeps source timestamps");
        require(recorder.records[i].data == frame(int(i)), "passthrough keeps frame bytes");
    }
}

void interpolationGraph() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    pfvr::FrcCounters cpuCounters{};
    const auto recorder = runGraph(24, false, false, &cpuCounters);
    require(recorder.records.size() == 60, "24 -> 60 emits 60 frames through the graph");
    require(cpuCounters.interpolation == 1, "interpolation is reported");
    require(cpuCounters.framesIn == 24 && cpuCounters.framesOut == 60 && cpuCounters.dropped == 0,
            "interpolation counters");
    require(cpuCounters.accelerated == 0, "CPU run reports the CPU backend");
    require(recorder.records.front().start == 0, "first output starts at zero");
    for (std::size_t i = 1; i < recorder.records.size(); ++i) {
        const auto step = recorder.records[i].start - recorder.records[i - 1].start;
        require(step == 166666 || step == 166667, "output stamps are 1/60 s apart");
    }
    require(recorder.eos, "end of stream reaches the sink");
    require(recorder.records.front().data == frame(0), "first output is the source frame");

    // The GPU backend must produce the same frames as the CPU reference.
    _putenv_s("POLARISFLOW_FRC_GPU", "1");
    pfvr::FrcCounters gpuCounters{};
    const auto accelerated = runGraph(24, false, false, &gpuCounters);
    require(gpuCounters.framesIn == 24 && gpuCounters.framesOut == 60,
            "accelerated backend keeps the frame counts");
    require(accelerated.records.size() == recorder.records.size(),
            "accelerated backend keeps the frame count");
    for (std::size_t i = 0; i < recorder.records.size(); ++i) {
        require(accelerated.records[i].start == recorder.records[i].start,
                "accelerated backend keeps the timestamps");
        require(accelerated.records[i].data == recorder.records[i].data,
                "accelerated backend matches the CPU frames");
    }
}

void flushGraph() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    pfvr::FrcCounters counters{};
    const auto recorder = runGraph(3, false, true, &counters);
    require(recorder.records.size() == 8, "flush restarts the cadence");
    require(recorder.records.front().start == 0, "timestamps restart after flush");
    // Three frames before the flush emit six slots; the three after emit eight.
    require(counters.framesIn == 6 && counters.framesOut == 14, "flush counters");
}

// 23.976 sources must keep their exact rational rate instead of rounding to 24.
void fractionalRate() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    pfvr::FrcCounters counters{};
    const auto recorder = runGraph(24, false, false, &counters, 417083);
    require(counters.sourceNum == 24000 && counters.sourceDen == 1001,
            "23.976 source rate is exact");
    require(counters.targetNum == 60000 && counters.targetDen == 1001,
            "59.94 target rate is exact");
    require(recorder.records.size() == 60, "23.976 -> 59.94 emits 60 frames");
    for (std::size_t i = 1; i < recorder.records.size(); ++i) {
        const auto step = recorder.records[i].start - recorder.records[i - 1].start;
        require(step == 166833 || step == 166834, "59.94 stamps are 1001/60000 apart");
    }
}

// Hardware decoders hand over row-padded NV12; the filter must accept it and
// deliver padded frames while computing on packed ones.
void paddedInput() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    pfvr::FrcCounters counters{};
    const auto padded = runGraph(24, false, false, &counters, 416667, 384);
    const auto packed = runGraph(24, false, false, nullptr, 416667, 0);
    require(padded.records.size() == packed.records.size(),
            "padded input keeps the frame count");
    require(counters.framesIn == 24 && counters.framesOut == 60, "padded input counters");
    for (std::size_t i = 0; i < padded.records.size(); ++i) {
        require(padded.records[i].start == packed.records[i].start,
                "padded input keeps timestamps");
        require(unpack(padded.records[i].data, 384) == packed.records[i].data,
                "padded input rounds trips through the pipeline");
    }
}

// After a seek the source restarts at the segment start; the filter must keep
// output timestamps in that media time base instead of starting at zero.
void seekOffset() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    const REFERENCE_TIME offset = 50000000; // 5 s
    const auto recorder = runGraph(24, false, false, nullptr, 416667, 0, offset);
    require(recorder.records.size() == 60, "seek keeps the cadence");
    const REFERENCE_TIME first = recorder.records.front().start;
    require(first >= offset && first < offset + 20000, "first stamp follows the segment start");
    for (std::size_t i = 1; i < recorder.records.size(); ++i) {
        const auto step = recorder.records[i].start - recorder.records[i - 1].start;
        require(step >= 165000 && step <= 168000, "seek keeps 60 fps spacing");
    }
}

// P010/P016 sources are forwarded untouched; interpolation stays 8-bit only.
void tenBitPassthrough() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    pfvr::FrcCounters counters{};
    const auto recorder =
        runGraph(12, false, false, &counters, 416667, 0, 0, pfvr::subtypeP010, 2);
    require(recorder.records.size() == 12, "10-bit forwards every frame");
    require(counters.framesIn == 12 && counters.framesOut == 12, "10-bit counters");
    for (std::size_t i = 0; i < recorder.records.size(); ++i)
        require(recorder.records[i].data == wideFrame(int(i)), "10-bit keeps frame bytes");
}

struct SegmentPlan {
    bool newSegment = true;
    REFERENCE_TIME segmentStart = 40000000;
    REFERENCE_TIME firstPts = 40000000;
};

std::vector<Byte> flatFrame(Byte value) {
    return std::vector<Byte>(std::size_t(320) * 180 * 3 / 2, value);
}

// Drives A -> BeginFlush -> EndFlush -> [NewSegment] -> B -> EOS in one graph.
// A frames are luma 64, B frames luma 192, so segment membership stays visible
// even through the interpolation blend.
Recorder segmentRun(const SegmentPlan &plan) {
    Recorder recorder;
    IGraphBuilder *graph = nullptr;
    check(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_IGraphBuilder,
                           reinterpret_cast<void **>(&graph)),
          "segment graph");
    IBaseFilter *filter = nullptr;
    check(pfvr::createFilter(IID_IBaseFilter, reinterpret_cast<void **>(&filter)),
          "create segment filter");
    auto *sink = new SinkFilter(&recorder);
    check(graph->AddFilter(filter, L"frc"), "add segment filter");
    check(graph->AddFilter(sink, L"sink"), "add segment sink");

    VIDEOINFOHEADER header{};
    AM_MEDIA_TYPE type = mediaType(header);
    IPin *output = nullptr;
    IPin *input = nullptr;
    IPin *sinkPin = nullptr;
    check(filter->FindPin(L"Output", &output), "segment output pin");
    check(filter->FindPin(L"Input", &input), "segment input pin");
    check(sink->FindPin(L"In", &sinkPin), "segment sink pin");
    check(graph->ConnectDirect(output, sinkPin, &type), "connect segment sink");
    UpstreamPin upstream;
    check(input->Connect(&upstream, &type), "connect segment upstream");
    IMemInputPin *memory = nullptr;
    check(input->QueryInterface(IID_IMemInputPin, reinterpret_cast<void **>(&memory)),
          "segment allocator interface");

    const auto push = [&](Byte value, REFERENCE_TIME start) {
        auto *sample = new Sample;
        sample->buffer = flatFrame(value);
        sample->actual = long(sample->buffer.size());
        sample->start = start;
        sample->stop = start + 416667;
        check(memory->Receive(sample), "deliver a segment frame");
        sample->Release();
    };
    for (int i = 0; i < 4; ++i)
        push(64, REFERENCE_TIME(i) * 416667);
    check(input->BeginFlush(), "begin segment flush");
    check(input->EndFlush(), "end segment flush");
    if (plan.newSegment)
        check(input->NewSegment(plan.segmentStart, plan.segmentStart + 10000000, 1.0),
              "new segment");
    for (int i = 0; i < 4; ++i)
        push(192, plan.firstPts + REFERENCE_TIME(i) * 416667);
    check(input->EndOfStream(), "segment end of stream");

    memory->Release();
    input->Release();
    output->Release();
    sinkPin->Release();
    filter->Release();
    sink->Release();
    graph->Release();
    return recorder;
}

// First record index belonging to segment B (luma 192) and the boundary checks.
std::size_t segmentBoundary(const Recorder &recorder) {
    std::size_t boundary = 0;
    while (boundary < recorder.records.size() && recorder.records[boundary].data[0] < 128)
        ++boundary;
    require(boundary > 0 && boundary < recorder.records.size(),
            "both segments produced frames");
    for (std::size_t i = 0; i < boundary; ++i)
        require(recorder.records[i].data[0] == 64, "segment A keeps its pixels");
    for (std::size_t i = boundary; i < recorder.records.size(); ++i)
        require(recorder.records[i].data[0] == 192, "segment B keeps its pixels");
    return boundary;
}

void segmentSwitch() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");

    // Forward seek: declared segment start and first sample PTS agree.
    const auto forward = segmentRun({true, 40000000, 40000000});
    const std::size_t forwardBoundary = segmentBoundary(forward);
    require(forward.records[forwardBoundary].start == 40000000,
            "forward seek starts at the new segment's first PTS");
    for (std::size_t i = 0; i < forwardBoundary; ++i)
        require(forward.records[i].start < 40000000, "no A frame lands in the B segment");
    for (std::size_t i = forwardBoundary; i < forward.records.size(); ++i)
        require(forward.records[i].start >= 40000000, "no B frame lands in the A segment");

    // Backward seek: the timeline restarts below the previous segment.
    const auto backward = segmentRun({true, 10000000, 10000000});
    const std::size_t backwardBoundary = segmentBoundary(backward);
    require(backward.records[backwardBoundary].start == 10000000,
            "backward seek follows the new first PTS");

    // Flush without NewSegment still anchors to the first B sample.
    const auto plain = segmentRun({false, 0, 40000000});
    const std::size_t plainBoundary = segmentBoundary(plain);
    require(plain.records[plainBoundary].start == 40000000,
            "flush without NewSegment anchors to the first sample");

    // Declared segment start 4 s but samples restart at 0: current behaviour
    // follows the sample PTS; AV-04 decides the final policy.
    const auto zero = segmentRun({true, 40000000, 0});
    const std::size_t zeroBoundary = segmentBoundary(zero);
    require(zero.records[zeroBoundary].start == 0,
            "segment start without matching sample PTS is recorded as-is");
}

struct Harness {
    Recorder recorder;
    IGraphBuilder *graph = nullptr;
    IBaseFilter *filter = nullptr;
    SinkFilter *sink = nullptr;
    SinkPin *pin = nullptr;
    IPin *input = nullptr, *output = nullptr, *sinkPin = nullptr;
    IMemInputPin *memory = nullptr;
    UpstreamPin upstream;

    Harness(const GUID &subtype = MEDIASUBTYPE_NV12, int bpp = 1) : bpp_(bpp) {
        check(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_IGraphBuilder,
                               reinterpret_cast<void **>(&graph)),
              "harness graph");
        check(pfvr::createFilter(IID_IBaseFilter, reinterpret_cast<void **>(&filter)),
              "harness filter");
        sink = new SinkFilter(&recorder);
        pin = sink->pin();
        check(graph->AddFilter(filter, L"frc"), "add harness filter");
        check(graph->AddFilter(sink, L"sink"), "add harness sink");
        VIDEOINFOHEADER header{};
        AM_MEDIA_TYPE type = mediaType(header, 416667, 0, subtype, bpp);
        check(filter->FindPin(L"Output", &output), "harness output pin");
        check(filter->FindPin(L"Input", &input), "harness input pin");
        check(sink->FindPin(L"In", &sinkPin), "harness sink pin");
        check(graph->ConnectDirect(output, sinkPin, &type), "connect harness sink");
        check(input->Connect(&upstream, &type), "connect harness upstream");
        check(input->QueryInterface(IID_IMemInputPin, reinterpret_cast<void **>(&memory)),
              "harness allocator interface");
    }
    ~Harness() {
        if (memory)
            memory->Release();
        if (input)
            input->Release();
        if (output)
            output->Release();
        if (sinkPin)
            sinkPin->Release();
        if (filter)
            filter->Release();
        // The graph owns the sink filter; releasing it here would drop its ref.
        if (graph)
            graph->Release();
    }
    HRESULT push(Byte value, REFERENCE_TIME start, bool hasTime = true) {
        auto *sample = new Sample;
        sample->buffer = bpp_ == 1 ? flatFrame(value) : wideFrame(value);
        sample->actual = long(sample->buffer.size());
        sample->hasTime = hasTime;
        sample->start = start;
        sample->stop = start + 416667;
        const HRESULT hr = memory->Receive(sample);
        sample->Release();
        return hr;
    }
    pfvr::FrcCounters counters() {
        pfvr::FrcCounters out{};
        pfvr::IFrcStatus *status = nullptr;
        if (SUCCEEDED(filter->QueryInterface(pfvr::frcStatusId,
                                             reinterpret_cast<void **>(&status)))) {
            status->Read(&out);
            status->Release();
        }
        return out;
    }

    pfvr::FrcSnapshotV1 snapshot() {
        pfvr::FrcSnapshotV1 out{};
        out.size = 0;
        pfvr::IFrcSnapshot *snapshot = nullptr;
        if (SUCCEEDED(filter->QueryInterface(pfvr::frcSnapshotId,
                                             reinterpret_cast<void **>(&snapshot))) &&
            snapshot) {
            snapshot->Read(&out);
            snapshot->Release();
        }
        return out;
    }

    int bpp_ = 1;
};

// A sink blocked inside Receive must not deadlock BeginFlush, and no stale
// frame may follow the flush into the next segment.
void flushDuringDelivery() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    Harness harness;
    HANDLE entered = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE release = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    harness.pin->setBarrier(entered, release);
    harness.pin->blockAt = 1;
    std::atomic<bool> workerDone{false};
    std::thread worker([&] {
        for (int i = 0; i < 4; ++i) {
            if (harness.push(64, REFERENCE_TIME(i) * 416667) != S_OK)
                break;
        }
        workerDone = true;
    });
    require(WaitForSingleObject(entered, 3000) == WAIT_OBJECT_0, "sink blocks in Receive");
    require(!workerDone.load(), "stream thread is blocked with the sink");
    auto flush = std::async(std::launch::async, [&] { return harness.input->BeginFlush(); });
    const bool flushed = flush.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    if (!flushed)
        SetEvent(release);
    require(flushed, "BeginFlush completes while the sink holds a sample");
    check(flush.get(), "begin flush during delivery");
    check(harness.input->EndFlush(), "end flush during delivery");
    worker.join();
    require(workerDone.load(), "stream thread recovered after the flush");

    const std::size_t boundary = harness.recorder.records.size();
    harness.pin->blockAt = -1;
    check(harness.push(192, 40000000), "post-flush frame accepted");
    check(harness.push(192, 40416667), "second post-flush frame accepted");
    require(harness.recorder.records.size() > boundary, "post-flush frames delivered");
    for (std::size_t i = boundary; i < harness.recorder.records.size(); ++i)
        require(harness.recorder.records[i].data[0] == 192,
                "post-flush records belong to the new segment");
    CloseHandle(entered);
    CloseHandle(release);
}

// The sink rejects the second delivered frame: only one success is counted,
// further samples are refused, and a flush reopens delivery.
void rejectionStopsSending() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    Harness harness;
    harness.pin->rejectAt = 1;
    check(harness.push(64, 0), "first input accepted");
    // This input produces two outputs: the first is accepted, the second rejected.
    harness.push(64, 416667);
    const auto before = harness.counters();
    require(before.framesIn == 2, "both inputs counted before the rejection");
    require(before.framesOut == 1, "rejection counts only the accepted frame");
    require(harness.recorder.records.size() == 1, "rejected frame is not recorded");

    harness.push(64, 833334);
    const auto stalled = harness.counters();
    require(stalled.framesOut == 1, "delivery stays stopped after a rejection");

    check(harness.input->BeginFlush(), "flush after rejection");
    check(harness.input->EndFlush(), "end flush after rejection");
    harness.pin->rejectAt = -1;
    check(harness.push(192, 40000000), "delivery resumes after the flush");
    check(harness.push(192, 40416667), "second frame after the flush");
    const auto after = harness.counters();
    require(after.framesOut > 1, "successful deliveries resume after the flush");
    require(harness.recorder.records.back().data[0] == 192,
            "recovered frames carry the new segment pixels");
}

// AV-03: the presentation target depends on Run.tStart, the segment start and
// its rate, never on when a sample happened to arrive.
void timingFormula() {
    pfvr::Presentation p{};
    require(!p.valid(), "no timeline before Run");
    p = {10000000, 40000000, 1.0, true};
    require(p.due(0) == 10000000, "stream time zero maps to tStart");
    require(p.due(416667) == 10416667, "first frame maps to tStart + 41.67 ms");
    require(p.due(833334) == 10833334, "target is arrival independent");
    p.rate = 2.0;
    require(p.due(833334) == 10416667, "2x rate halves the stream time");
    p.rate = 0.5;
    require(p.due(833334) == 11666668, "0.5x rate doubles the stream time");
    p = {0, 0, 1.0, true};
    require(p.due(-1000000) == -1000000, "preroll maps before tStart");
    require(p.lateBy(5000, 0) == 5000, "lateness is measured in the same clock domain");
    p.known = false;
    require(!p.valid(), "unknown timeline is not used");
}

// AV-04: leading frames without timestamps are back-filled from the first
// valid PTS (CFR assumption); all-missing drops to an explicit zero base;
// preroll, gaps and new segments are flagged instead of reusing old state.
void timestampRecovery() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");

    {
        Harness h;
        h.push(64, 0, false);
        h.push(64, 416667, true);
        h.push(64, 833334, true);
        require(!h.recorder.records.empty(), "back-filled frames delivered");
        require(h.recorder.records.front().start == 0,
                "base back-calculated from the first valid PTS");
        require(h.recorder.records.front().discontinuity,
                "first output is flagged discontinuity");
    }
    {
        Harness h;
        h.push(64, 0, false);
        h.push(64, 0, false);
        h.push(64, 833334, true);
        require(!h.recorder.records.empty(), "two missing stamps back-filled");
        require(h.recorder.records.front().start == 0,
                "index back-calculation covers two frames");
    }
    {
        Harness h;
        for (int i = 0; i < 3; ++i)
            h.push(64, 0, false);
        check(h.input->EndOfStream(), "end of stream without timestamps");
        require(!h.recorder.records.empty(), "degraded path still delivers");
        require(h.recorder.records.front().start == 0, "degraded base is zero");
    }
    {
        Harness h;
        h.push(64, -416667, true);
        h.push(64, 0, true);
        h.push(64, 416667, true);
        bool negative = false;
        for (const auto &record : h.recorder.records)
            if (record.start < 0) {
                require(record.preroll, "negative output is flagged preroll");
                negative = true;
            }
        require(negative, "negative timestamps are delivered");
    }
    {
        Harness h;
        h.push(64, 0, true);
        h.push(64, 416667, true);
        const std::size_t before = h.recorder.records.size();
        h.push(64, 2416667, true);
        h.push(64, 2833334, true);
        bool flagged = false;
        for (std::size_t i = before; i < h.recorder.records.size(); ++i) {
            if (h.recorder.records[i].start >= 2416667) {
                require(h.recorder.records[i].discontinuity,
                        "gap output is flagged discontinuity");
                flagged = true;
                break;
            }
        }
        require(flagged, "frames after the gap are delivered");
    }
    {
        Harness h;
        h.push(64, 50000000, true);
        h.push(64, 50416667, true);
        check(h.input->BeginFlush(), "flush old segment");
        check(h.input->EndFlush(), "end old segment");
        check(h.input->NewSegment(40000000, 50000000, 1.0), "new segment after a 50 s base");
        const std::size_t boundary = h.recorder.records.size();
        h.push(64, 0, false);
        h.push(192, 40416667, true);
        require(h.recorder.records.size() > boundary, "new segment delivered");
        require(h.recorder.records[boundary].start == 40000000,
                "new segment base is back-calculated, not inherited");
    }
}

// Third VFR strike switches the segment to passthrough; EOS must not append a
// stale interpolated tail after the forwarded frame.
void variableIntervalsFallback() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    Harness h;
    h.push(64, 0, true);
    h.push(64, 1000000, true);
    h.push(64, 2000000, true);
    h.push(64, 3000000, true);
    check(h.input->EndOfStream(), "eos after the VFR fallback");
    require(!h.recorder.records.empty(), "fallback still delivers frames");
    REFERENCE_TIME previous = -1;
    for (const auto &record : h.recorder.records) {
        require(record.start >= previous, "outputs stay ordered after the VFR fallback");
        previous = record.start;
    }
}

// A missing timestamp in the middle of a CFR segment must not be mistaken for
// a break: the expected interval spans two source frames.
void missingStampInsideSegment() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    Harness h;
    h.push(64, 0, true);
    h.push(64, 0, false);
    h.push(64, 833334, true);
    require(!h.recorder.records.empty(), "frames delivered across a missing stamp");
    require(h.recorder.records.front().start == 0, "base stays at the segment start");
    require(h.recorder.records.size() >= 2, "cadence continues after a missing stamp");
    require(h.recorder.records[1].start - h.recorder.records[0].start <= 200000,
            "no gap reset for a single missing stamp");
}

// After the downstream rejects a frame, EOS must not flush another one.
void eosAfterRejection() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    Harness h;
    h.pin->rejectAt = 1;
    h.push(64, 0);
    h.push(64, 416667);
    require(h.counters().framesOut == 1, "only the accepted frame counted");
    const std::size_t records = h.recorder.records.size();
    check(h.input->EndOfStream(), "eos after a rejection");
    require(h.recorder.records.size() == records, "EOS does not deliver after a rejection");
}

// OSD-01: versioned snapshot with validity bits, path and rates.
void snapshotApi() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    {
        Harness h;
        h.push(64, 0);
        h.push(64, 416667);
        const auto snapshot = h.snapshot();
        require(snapshot.version == 2 && snapshot.size == sizeof(pfvr::FrcSnapshotV1),
                "snapshot header");
        require((snapshot.valid & pfvr::frcValidCounters) != 0, "counters are valid");
        require((snapshot.valid & pfvr::frcValidPath) != 0, "path is valid");
        require(snapshot.path == pfvr::frcPathInterpolated, "interpolated path reported");
        require(snapshot.bits == 8, "8-bit depth reported");
        require(snapshot.framesIn >= 2 && snapshot.framesOut >= 1, "counters populated");
        require(snapshot.sourceNum > 0 && snapshot.targetNum > 0, "rates populated");
        require(snapshot.width == 320 && snapshot.height == 180, "resolution populated");
        require(snapshot.backend[0] != 0, "backend populated");
        require(snapshot.radius > 0, "radius populated");

        pfvr::IFrcSnapshot *iface = nullptr;
        check(h.filter->QueryInterface(pfvr::frcSnapshotId, reinterpret_cast<void **>(&iface)),
              "snapshot interface");
        pfvr::FrcSnapshotV1 tiny{};
        tiny.size = 8;
        require(iface->Read(&tiny) == E_INVALIDARG, "small snapshot buffer rejected");
        iface->Release();
    }
    {
        Harness h(pfvr::subtypeP010, 2);
        h.push(64, 0);
        h.push(64, 416667);
        const auto snapshot = h.snapshot();
        require(snapshot.path == pfvr::frcPathTenBitPassthrough,
                "10-bit input reports passthrough");
        require(snapshot.bits == 10, "10-bit depth reported");
    }
    _putenv_s("POLARISFLOW_FRC", "0");
    {
        Harness h;
        h.push(64, 0);
        h.push(64, 416667);
        const auto snapshot = h.snapshot();
        require(snapshot.path == pfvr::frcPathPassthrough, "disabled filter reports passthrough");
    }
    _putenv_s("POLARISFLOW_FRC", "1");
}

// OSD-03: segments, manual mark and JSON/CSV text export.
void diagnosticsApi() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    Harness h;
    h.push(64, 0);
    h.push(64, 416667);
    h.push(64, 833333);
    check(h.input->BeginFlush(), "flush begin");
    check(h.input->EndFlush(), "flush end");
    h.push(64, 1250000);
    h.push(64, 1666667);

    pfvr::IFrcDiag *diag = nullptr;
    check(h.filter->QueryInterface(pfvr::frcDiagId, reinterpret_cast<void **>(&diag)),
          "diagnostics interface");
    std::uint32_t count = 0, total = 0;
    check(diag->GetTimeline(nullptr, 0, &count, &total), "timeline size query");
    require(total >= 2, "flush starts a second segment");
    std::vector<pfvr::FrcSegmentV1> segments(total);
    check(diag->GetTimeline(segments.data(), total, &count, &total), "timeline copy");
    require(count == total, "timeline copies every segment");
    require(segments[0].flags == 2, "first segment closed by flush");

    std::uint32_t required = 0;
    check(diag->GetTimelineText(0, nullptr, 0, &required), "timeline json size");
    std::wstring json(required, L'\0');
    check(diag->GetTimelineText(0, json.data(), required, &required), "timeline json copy");
    require(json.find(L"\"segments\"") != std::wstring::npos, "timeline json has segments");

    check(diag->MarkNow(), "manual mark");
    std::uint32_t records = 0;
    check(diag->GetRecordCount(&records), "record count");
    require(records >= 1, "manual mark creates a record immediately");
    pfvr::FrcRecordInfoV1 info{};
    check(diag->GetRecordInfo(0, &info), "record info");
    require(info.reason == 9 && info.events >= 1 && info.t1Ms > info.t0Ms,
            "record info describes the mark window");
    std::uint32_t recordRequired = 0;
    check(diag->GetRecordText(0, 0, nullptr, 0, &recordRequired), "record json size");
    std::wstring record(recordRequired, L'\0');
    check(diag->GetRecordText(0, 0, record.data(), recordRequired, &recordRequired),
          "record json copy");
    require(record.find(L"\"events\"") != std::wstring::npos, "record json has events");
    std::uint32_t replayRequired = 0;
    check(diag->GetRecordReplayText(0, nullptr, 0, &replayRequired), "replay text size");
    std::wstring replay(replayRequired, L'\0');
    check(diag->GetRecordReplayText(0, replay.data(), replayRequired, &replayRequired),
          "replay text copy");
    require(replay.rfind(L"version 1", 0) == 0, "replay text starts with version");
    require(replay.find(L"events ") != std::wstring::npos, "replay text has event count");

    std::uint32_t csvRequired = 0;
    check(diag->GetTimelineText(1, nullptr, 0, &csvRequired), "timeline csv size");
    std::wstring csv(csvRequired, L'\0');
    check(diag->GetTimelineText(1, csv.data(), csvRequired, &csvRequired), "timeline csv copy");
    require(csv.find(L"start_ms") != std::wstring::npos, "timeline csv header");
    diag->Release();
    check(h.filter->Stop(), "stop diagnostics filter");
}

// OSD-03: replay the recorded segment/flush boundaries into a clean graph.
void diagnosticsReplay() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    Harness source;
    source.push(64, 0);
    source.push(64, 416667);
    check(source.input->BeginFlush(), "source flush begin");
    check(source.input->EndFlush(), "source flush end");
    source.push(64, 1250000);
    source.push(64, 1666667);
    pfvr::IFrcDiag *diag = nullptr;
    check(source.filter->QueryInterface(pfvr::frcDiagId, reinterpret_cast<void **>(&diag)),
          "source diagnostics");
    check(diag->MarkNow(), "source mark");
    std::uint32_t required = 0;
    check(diag->GetRecordReplayText(0, nullptr, 0, &required), "replay size");
    std::wstring replay(required, L'\0');
    check(diag->GetRecordReplayText(0, replay.data(), required, &required), "replay copy");
    require(replay.rfind(L"version 1", 0) == 0, "replay starts with version");

    Harness target;
    target.push(64, 0);
    bool flushBegin = false;
    bool flushEnd = false;
    REFERENCE_TIME nextStart = 500000;
    std::wistringstream lines(replay);
    std::wstring line;
    while (std::getline(lines, line)) {
        unsigned long long offset = 0;
        unsigned type = 0;
        long long a = 0, b = 0;
        if (swscanf_s(line.c_str(), L"event %llu %u %lld %lld", &offset, &type, &a, &b) != 4)
            continue;
        if (type == 1) {
            check(target.input->NewSegment(static_cast<REFERENCE_TIME>(a), 0, double(b) / 1000.0),
                  "replay segment");
        } else if (type == 3) {
            check(target.input->BeginFlush(), "replay flush begin");
            flushBegin = true;
        } else if (type == 4) {
            check(target.input->EndFlush(), "replay flush end");
            target.push(64, nextStart);
            nextStart += 416667;
            flushEnd = true;
        }
    }
    require(flushBegin && flushEnd, "replay contains flush boundaries");
    std::uint32_t count = 0, sourceTotal = 0;
    check(diag->GetTimeline(nullptr, 0, &count, &sourceTotal), "source timeline");
    require(sourceTotal >= 2, "source record spans two segments");
    diag->Release();

    pfvr::IFrcDiag *targetDiag = nullptr;
    check(target.filter->QueryInterface(pfvr::frcDiagId, reinterpret_cast<void **>(&targetDiag)),
          "target diagnostics");
    std::uint32_t targetTotal = 0;
    check(targetDiag->GetTimeline(nullptr, 0, &count, &targetTotal), "target timeline");
    std::vector<pfvr::FrcSegmentV1> segments(targetTotal);
    check(targetDiag->GetTimeline(segments.data(), targetTotal, &count, &targetTotal),
          "target segments");
    require(targetTotal >= 2, "replay creates the second segment");
    require(segments[0].flags == 2, "replay closes the first segment on flush");
    targetDiag->Release();
    check(source.filter->Stop(), "stop source");
    check(target.filter->Stop(), "stop target");
}

// OSD-04: wrapper-level stage timings and the unsupported GPU/Present columns.
void perfApi() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    Harness h;
    for (int i = 0; i < 6; ++i)
        h.push(64, REFERENCE_TIME(i) * 416667);
    pfvr::IFrcPerf *perf = nullptr;
    check(h.filter->QueryInterface(pfvr::frcPerfId, reinterpret_cast<void **>(&perf)),
          "performance interface");
    pfvr::FrcPerfSnapshotV1 snapshot{};
    snapshot.size = 0;
    check(perf->Read(&snapshot), "read performance snapshot");
    require(snapshot.version == 1 && snapshot.size == sizeof(pfvr::FrcPerfSnapshotV1),
            "performance header");
    require(snapshot.stages[pfvr::frcPerfGenerate].valid == 1 &&
                snapshot.stages[pfvr::frcPerfGenerate].samples > 0,
            "generate stage measured");
    require(snapshot.stages[pfvr::frcPerfDeliver].valid == 1 &&
                snapshot.stages[pfvr::frcPerfDeliver].samples > 0,
            "deliver stage measured");
    require(snapshot.stages[pfvr::frcPerfGenerate].cpu == 1 &&
                snapshot.stages[pfvr::frcPerfDeliver].cpu == 0,
            "CPU and wait stages are distinguished");
    require(snapshot.stages[pfvr::frcPerfLockWait].valid == 1, "lock wait measured");
    require(snapshot.stages[pfvr::frcPerfPresent].valid == 0, "present stays unsupported");
    require(snapshot.stages[pfvr::frcPerfSynthesis].valid == 0,
            "GPU synthesis stays unsupported");
    require(snapshot.memoryValid == 1 && snapshot.frameBytes > 0 && snapshot.estimatedBytes > 0,
            "memory estimate present");
    perf->Release();
    check(h.filter->Stop(), "stop performance filter");
}

// OSD-05: Pair exposes motion/residual/confidence without changing synthesis.
void pairStatistics() {
    const int width = 64, height = 64;
    const std::size_t bytes = std::size_t(width) * height * 3 / 2;
    polaris::Frame a(bytes, 0), b(bytes, 0);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            a[std::size_t(y) * width + x] = static_cast<Byte>((x * 5 + y * 3) & 0xff);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            b[std::size_t(y) * width + x] = a[std::size_t(y) * width + (x > 0 ? x - 1 : 0)];
    polaris::CpuMatcher matcher;
    const polaris::Size size{width, height};
    polaris::Pair pair(size, polaris::View(a), polaris::View(b), matcher, 4,
                       polaris::Mode::Balanced);
    const polaris::PairStats stats = pair.stats();
    require(stats.blocks > 0, "pair stats cover the motion grid");
    require((stats.meanX > 0.2 || stats.meanX < -0.2) && stats.meanY < 1.0,
            "pair motion follows the shifted frame");
    require(stats.residual >= 0.0 && stats.residual <= 255.0, "residual in luma range");
    require(stats.confidence >= 0.0 && stats.confidence <= 1.0, "confidence normalized");
    polaris::Pair identical(size, polaris::View(a), polaris::View(a), matcher, 4,
                            polaris::Mode::Balanced);
    require(identical.stats().same, "identical frames are reported as same");
}

// OSD-05: filter snapshot and the unsupported ROI freeze bit.
void algoApi() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    Harness h;
    h.push(64, 0);
    h.push(64, 416667);
    h.push(64, 833333);
    pfvr::IFrcAlgo *algo = nullptr;
    check(h.filter->QueryInterface(pfvr::frcAlgoId, reinterpret_cast<void **>(&algo)),
          "algorithm interface");
    pfvr::FrcAlgoSnapshotV1 snapshot{};
    snapshot.size = 0;
    check(algo->Read(&snapshot), "read algorithm snapshot");
    require(snapshot.version == 1 && snapshot.size == sizeof(pfvr::FrcAlgoSnapshotV1),
            "algorithm header");
    require((snapshot.valid & 1) != 0, "phase is valid");
    require((snapshot.valid & 16) != 0, "cut flag is valid");
    require(snapshot.same == 1, "constant frames are reported same");
    require((snapshot.valid & 32) == 0 && snapshot.frozen == 0,
            "ROI freeze stays unsupported");
    algo->Release();
    check(h.filter->Stop(), "stop algorithm filter");
}

// CP-01: capabilities, revision checks, preview transactions and instance ids.
void controlApi() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    Harness first;
    Harness second;
    pfvr::IFrcControl *control = nullptr;
    pfvr::IFrcControl *other = nullptr;
    check(first.filter->QueryInterface(pfvr::frcControlId,
                                       reinterpret_cast<void **>(&control)),
          "control interface");
    check(second.filter->QueryInterface(pfvr::frcControlId,
                                        reinterpret_cast<void **>(&other)),
          "second control interface");

    pfvr::FrcStageDescriptorV1 stage{};
    stage.size = 0;
    std::uint32_t count = 0, total = 0;
    check(control->GetCapabilities(&stage, 1, &count, &total), "capabilities");
    require(count == 1 && total == 1, "one stage registered");
    require(std::wcscmp(stage.stageId, L"frc") == 0 && stage.paramCount == 4,
            "stage descriptor contents");

    pfvr::FrcActiveV1 activeA{};
    pfvr::FrcActiveV1 activeB{};
    activeA.size = 0;
    activeB.size = 0;
    check(control->GetActive(&activeA), "active config");
    check(other->GetActive(&activeB), "second active config");
    require(activeA.revision >= 1 && activeA.config.instanceId != 0, "active revision/id");
    require(activeA.config.instanceId != activeB.config.instanceId, "instances are isolated");
    require(activeA.source == pfvr::frcSourceEnvironment, "environment reported as source");
    pfvr::FrcOsdStateV1 osdState{};
    osdState.size = 0;
    check(control->GetOsdState(&osdState), "osd state");
    require(osdState.enabled == 0 && std::wcscmp(osdState.hotkey, L"F2") == 0,
            "transform build reports OSD disabled");

    pfvr::FrcConfigV1 config{};
    config.size = sizeof(config);
    config.instanceId = activeA.config.instanceId;
    config.expectedRevision = activeA.revision;
    config.enabled = 1;
    config.radius = 99;
    pfvr::FrcValidationV1 validation{};
    validation.size = 0;
    check(control->Validate(&config, &validation), "validate out of range");
    require(validation.ok == 0 && std::wcsstr(validation.reason, L"radius") != nullptr,
            "radius range rejected");

    config.radius = activeA.config.radius;
    config.expectedRevision = activeA.revision + 5;
    check(control->Validate(&config, &validation), "validate stale");
    require(validation.ok == 0 && std::wcsstr(validation.reason, L"stale") != nullptr,
            "stale revision rejected");

    config.expectedRevision = activeA.revision;
    std::uint32_t preview = 0;
    check(control->BeginPreview(&config, &validation, &preview), "begin preview");
    require(validation.ok == 1 && preview != 0, "preview accepted");
    pfvr::FrcApplyV1 applied{};
    check(control->Apply(preview, &applied), "apply preview");
    require(applied.ok == 1 && applied.revision == activeA.revision + 1, "same config applies");
    check(control->Cancel(preview), "cancel applied preview");
    check(control->Cancel(preview), "cancel is idempotent");

    config.radius = activeA.config.radius == 8 ? 7 : activeA.config.radius + 1;
    config.expectedRevision = applied.revision;
    check(control->BeginPreview(&config, &validation, &preview), "begin changed preview");
    require(validation.ok == 1 && validation.requiresReconnect == 0,
            "radius change can be hot-applied");
    check(control->Apply(preview, &applied), "apply changed preview");
    require(applied.ok == 1 && applied.revision == activeA.revision + 2,
            "radius change applies at the frame boundary");
    check(first.push(64, 2000000), "frames continue after hot apply");
    pfvr::FrcActiveV1 after{};
    after.size = 0;
    check(control->GetActive(&after), "read active after hot apply");
    require(after.config.radius == config.radius, "new radius is active");

    // GPU backend changes still require a reconnect and must not change A.
    config.gpu = activeA.config.gpu == 0 ? 1 : 0;
    config.expectedRevision = after.revision;
    check(control->BeginPreview(&config, &validation, &preview), "begin GPU preview");
    require(validation.ok == 1 && validation.requiresReconnect == 1,
            "GPU change needs a reconnect");
    check(control->Apply(preview, &applied), "apply GPU preview");
    require(applied.ok == 0 && applied.requiresReconnect == 1,
            "GPU change is not hot-applied");
    pfvr::FrcActiveV1 unchanged{};
    unchanged.size = 0;
    check(control->GetActive(&unchanged), "read active after GPU refusal");
    require(unchanged.revision == after.revision && unchanged.config.gpu == activeA.config.gpu,
            "GPU refusal keeps A");

    // Toggling interpolation off is also a hot apply and playback continues.
    pfvr::FrcConfigV1 toggle = after.config;
    toggle.size = sizeof(toggle);
    toggle.instanceId = activeA.config.instanceId;
    toggle.expectedRevision = unchanged.revision;
    toggle.enabled = after.config.enabled ? 0 : 1;
    check(control->BeginPreview(&toggle, &validation, &preview), "begin enable preview");
    require(validation.ok == 1 && validation.requiresReconnect == 0,
            "enabled toggle can be hot-applied");
    check(control->Apply(preview, &applied), "apply enable preview");
    require(applied.ok == 1, "enabled toggle applies");
    check(first.push(64, 2500000), "frames continue after enable toggle");
    pfvr::FrcActiveV1 toggled{};
    toggled.size = 0;
    check(control->GetActive(&toggled), "read active after enable toggle");
    require(toggled.config.enabled == toggle.enabled, "enabled value is active");

    // Stale apply: open a preview, bump the revision with another preview, then
    // apply the old one.
    config.radius = after.config.radius;
    config.gpu = after.config.gpu;
    config.expectedRevision = toggled.revision;
    std::uint32_t slowPreview = 0;
    check(control->BeginPreview(&config, &validation, &slowPreview), "slow preview");
    std::uint32_t fastPreview = 0;
    check(control->BeginPreview(&config, &validation, &fastPreview), "fast preview");
    check(control->Apply(fastPreview, &applied), "fast apply");
    require(applied.ok == 1, "fast apply succeeds");
    check(control->Apply(slowPreview, &applied), "stale apply");
    require(applied.ok == 0 && std::wcsstr(applied.reason, L"stale") != nullptr,
            "stale preview is rejected and keeps A");

    control->Release();
    other->Release();
    check(first.filter->Stop(), "stop first control filter");
    check(second.filter->Stop(), "stop second control filter");
}

// CP-01: a synthesis exception degrades to passthrough and can be recovered by
// re-applying the same requested config.
void controlHealth() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    _putenv_s("POLARISFLOW_FRC_TEST_SYNTH_FAIL", "1");
    Harness h;
    check(h.push(64, 0), "failure frame forwarded");
    pfvr::IFrcControl *control = nullptr;
    check(h.filter->QueryInterface(pfvr::frcControlId, reinterpret_cast<void **>(&control)),
          "health control interface");
    pfvr::FrcHealthV1 health{};
    health.size = 0;
    check(control->GetHealth(&health), "read health");
    require(health.fallbackActive == 1 && health.synthesisFailures >= 1,
            "failure activates fallback");
    require(std::wcsstr(health.reason, L"injected") != nullptr, "failure reason is reported");
    check(h.push(64, 416667), "degraded frame forwarded");
    require(h.counters().framesOut >= 2, "passthrough keeps delivering");

    pfvr::FrcActiveV1 active{};
    active.size = 0;
    check(control->GetActive(&active), "active before recovery");
    pfvr::FrcConfigV1 config = active.config;
    config.size = sizeof(config);
    config.expectedRevision = active.revision;
    pfvr::FrcValidationV1 validation{};
    std::uint32_t preview = 0;
    check(control->BeginPreview(&config, &validation, &preview), "recovery preview");
    require(validation.ok == 1 && validation.requiresReconnect == 0, "recovery is hot");
    pfvr::FrcApplyV1 applied{};
    check(control->Apply(preview, &applied), "recovery apply");
    require(applied.ok == 1, "recovery rebuild succeeds");
    health.size = 0;
    check(control->GetHealth(&health), "health after recovery");
    require(health.fallbackActive == 0, "fallback clears after rebuild");
    check(h.push(64, 833333), "recovery seed frame");
    check(h.push(64, 1250000), "recovery pair frame");
    control->Release();
    _putenv_s("POLARISFLOW_FRC_TEST_SYNTH_FAIL", "");
    check(h.filter->Stop(), "stop health filter");
}

// CP-01: saved config wins over defaults, environment wins over saved, and a
// corrupt blob falls back to defaults.
void persistence() {
    const wchar_t *path = L"pf-config-test.bin";
    _putenv_s("POLARISFLOW_CONFIG_PATH", "pf-config-test.bin");
    _putenv_s("POLARISFLOW_FRC", "");
    _putenv_s("POLARISFLOW_FRC_GPU", "");
    _putenv_s("POLARISFLOW_FRC_RADIUS", "");
    DeleteFileW(path);

    Harness first;
    pfvr::IFrcControl *control = nullptr;
    check(first.filter->QueryInterface(pfvr::frcControlId, reinterpret_cast<void **>(&control)),
          "persistence control");
    pfvr::FrcActiveV1 active{};
    active.size = 0;
    check(control->GetActive(&active), "fresh active");
    require(active.source == pfvr::frcSourceDefault, "fresh key uses defaults");
    pfvr::FrcConfigV1 config = active.config;
    config.size = sizeof(config);
    config.instanceId = active.config.instanceId;
    config.expectedRevision = active.revision;
    config.enabled = 1;
    config.radius = 7;
    pfvr::FrcValidationV1 validation{};
    std::uint32_t preview = 0;
    check(control->BeginPreview(&config, &validation, &preview), "persist preview");
    require(validation.ok == 1 && validation.requiresReconnect == 0, "persist preview valid");
    pfvr::FrcApplyV1 applied{};
    check(control->Apply(preview, &applied), "persist apply");
    require(applied.ok == 1, "persist apply succeeds");
    control->Release();
    check(first.filter->Stop(), "stop persistence writer");

    Harness second;
    pfvr::IFrcControl *saved = nullptr;
    check(second.filter->QueryInterface(pfvr::frcControlId, reinterpret_cast<void **>(&saved)),
          "saved control");
    pfvr::FrcActiveV1 loaded{};
    loaded.size = 0;
    check(saved->GetActive(&loaded), "saved active");
    require(loaded.source == pfvr::frcSourceSaved && loaded.config.enabled == 1 &&
                loaded.config.radius == 7,
            "saved config is loaded by a new instance");
    saved->Release();
    check(second.filter->Stop(), "stop saved reader");

    _putenv_s("POLARISFLOW_FRC", "0");
    Harness third;
    pfvr::IFrcControl *overridden = nullptr;
    check(third.filter->QueryInterface(pfvr::frcControlId,
                                       reinterpret_cast<void **>(&overridden)),
          "override control");
    pfvr::FrcActiveV1 envActive{};
    envActive.size = 0;
    check(overridden->GetActive(&envActive), "override active");
    require(envActive.source == pfvr::frcSourceEnvironment && envActive.config.enabled == 0 &&
                envActive.config.radius == 7,
            "environment overrides enabled but keeps saved radius");
    overridden->Release();
    check(third.filter->Stop(), "stop override reader");

    _putenv_s("POLARISFLOW_FRC", "");
    _putenv_s("POLARISFLOW_FRC_GPU", "");
    HANDLE corruptFile =
        CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(corruptFile != INVALID_HANDLE_VALUE, "corrupt file created");
    const BYTE junk[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    DWORD written = 0;
    const BOOL wrote = WriteFile(corruptFile, junk, sizeof(junk), &written, nullptr);
    CloseHandle(corruptFile);
    require(wrote && written == sizeof(junk), "corrupt blob written");

    Harness fourth;
    pfvr::IFrcControl *corrupt = nullptr;
    check(fourth.filter->QueryInterface(pfvr::frcControlId,
                                        reinterpret_cast<void **>(&corrupt)),
          "corrupt control");
    pfvr::FrcActiveV1 fallback{};
    fallback.size = 0;
    check(corrupt->GetActive(&fallback), "corrupt active");
    require(fallback.source == pfvr::frcSourceDefault && fallback.config.enabled == 0 &&
                fallback.config.radius == 6,
            "corrupt blob falls back to defaults");
    corrupt->Release();
    check(fourth.filter->Stop(), "stop corrupt reader");

    _putenv_s("POLARISFLOW_FRC", "");
    _putenv_s("POLARISFLOW_CONFIG_PATH", "");
    DeleteFileW(path);
}

// CP-02: page draft model, validation, apply/cancel, locks and defaults.
void pageDraftController() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    Harness harness;
    pfvr::IFrcControl *control = nullptr;
    check(harness.filter->QueryInterface(pfvr::frcControlId,
                                         reinterpret_cast<void **>(&control)),
          "page control interface");
    pfvr::PageDraft draft;
    require(draft.Load(control), "page draft loads the active config");
    const std::uint32_t baseRadius = draft.active().config.radius;
    const std::uint32_t nextRadius = baseRadius == 8 ? 7 : baseRadius + 1;
    require(draft.setRadius(nextRadius), "radius draft is writable");
    require(draft.dirty(), "radius draft marks the page dirty");
    require(draft.Validate(), "radius draft validates");
    require(draft.validation().requiresReconnect == 0, "radius draft is hot applicable");
    require(draft.Apply(), "radius draft applies");
    require(draft.active().config.radius == nextRadius && !draft.dirty(),
            "applied draft matches the new active config");

    const std::uint32_t activeGpu = draft.active().config.gpu;
    require(draft.setGpu(activeGpu == 0), "gpu draft is writable");
    require(draft.Validate(), "gpu draft validates");
    require(draft.validation().requiresReconnect == 1, "gpu draft needs a reconnect");
    require(!draft.Apply(), "gpu draft is refused");
    require(draft.active().config.gpu == activeGpu, "refused apply keeps the active gpu");
    draft.Cancel();
    require(!draft.dirty(), "cancel restores the active config");

    draft.setLock(pfvr::PageDraft::lockRadius, true);
    const std::uint32_t lockedRadius = draft.draft().radius;
    require(!draft.setRadius(lockedRadius == 8 ? 7 : lockedRadius + 1),
            "locked radius rejects edits");
    require(draft.draft().radius == lockedRadius, "locked radius keeps its value");
    draft.setLock(pfvr::PageDraft::lockRadius, false);

    draft.setLock(pfvr::PageDraft::lockGpu, true);
    require(!draft.setGpu(activeGpu == 0), "locked gpu rejects edits");
    draft.setLock(pfvr::PageDraft::lockGpu, false);
    draft.setLock(pfvr::PageDraft::lockMode, true);
    require(!draft.setMode(1), "locked mode rejects edits");
    draft.setLock(pfvr::PageDraft::lockMode, false);

    // A reconnect-required change can be saved for the next launch while A
    // keeps running unchanged.
    _putenv_s("POLARISFLOW_CONFIG_PATH", "pf-page-test.bin");
    DeleteFileW(L"pf-page-test.bin");
    const std::uint32_t deferredGpu = draft.active().config.gpu ^ 1;
    require(draft.setGpu(deferredGpu != 0), "gpu draft for deferred save");
    require(draft.SaveDeferred(), "reconnect change is saved for the next launch");
    require(draft.active().config.gpu == activeGpu, "deferred save keeps the running config");
    _putenv_s("POLARISFLOW_FRC", "");
    _putenv_s("POLARISFLOW_FRC_GPU", "");
    Harness reader;
    pfvr::IFrcControl *readerControl = nullptr;
    check(reader.filter->QueryInterface(pfvr::frcControlId,
                                        reinterpret_cast<void **>(&readerControl)),
          "deferred reader control");
    pfvr::FrcActiveV1 loaded{};
    loaded.size = 0;
    check(readerControl->GetActive(&loaded), "deferred saved active");
    require(loaded.source == pfvr::frcSourceSaved && loaded.config.gpu == deferredGpu,
            "next launch picks up the deferred gpu");
    readerControl->Release();
    check(reader.filter->Stop(), "stop deferred reader");
    _putenv_s("POLARISFLOW_CONFIG_PATH", "");
    DeleteFileW(L"pf-page-test.bin");
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");

    draft.Defaults();
    require(draft.draft().enabled == 0 && draft.draft().radius == 4,
            "defaults are passthrough with radius 4");
    control->Release();
    check(harness.filter->Stop(), "stop page draft filter");
}

// CP-02: the page window wires the draft model to real controls.
void pageWindow() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    Harness harness;
    pfvr::IFrcControl *control = nullptr;
    check(harness.filter->QueryInterface(pfvr::frcControlId,
                                         reinterpret_cast<void **>(&control)),
          "page window control");
    pfvr::FrcActiveV1 active{};
    active.size = 0;
    check(control->GetActive(&active), "page window active");
    const std::uint32_t targetRadius = active.config.radius == 8 ? 7 : active.config.radius + 1;

    IPropertyPage *page = nullptr;
    check(pfvr::createPage(IID_IPropertyPage, reinterpret_cast<void **>(&page)),
          "create property page");
    IUnknown *target = nullptr;
    check(harness.filter->QueryInterface(IID_IUnknown, reinterpret_cast<void **>(&target)),
          "page target");
    check(page->SetObjects(1, &target), "page set objects");
    HWND host = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 600, 420, nullptr, nullptr,
                                nullptr, nullptr);
    require(host != nullptr, "page host window");
    RECT rect{0, 0, 520, 340};
    check(page->Activate(host, &rect, FALSE), "activate property page");
    HWND panel = FindWindowExW(host, nullptr, L"PolarisFlowPage", nullptr);
    require(panel != nullptr, "page panel exists");
    HWND radius = GetDlgItem(panel, 1002);
    HWND apply = GetDlgItem(panel, 2001);
    require(radius != nullptr && apply != nullptr, "page controls exist");
    SendMessageW(radius, CB_SETCURSEL, targetRadius - 1, 0);
    SendMessageW(panel, WM_COMMAND, MAKEWPARAM(1002, CBN_SELCHANGE),
                 reinterpret_cast<LPARAM>(radius));
    SendMessageW(panel, WM_COMMAND, MAKEWPARAM(2001, BN_CLICKED),
                 reinterpret_cast<LPARAM>(apply));
    pfvr::FrcActiveV1 updated{};
    updated.size = 0;
    check(control->GetActive(&updated), "page window updated active");
    require(updated.config.radius == targetRadius, "Apply commits the draft radius");
    page->Deactivate();
    DestroyWindow(host);
    target->Release();
    page->Release();
    control->Release();
    check(harness.filter->Stop(), "stop page window filter");
}

// CP-03: instances publish a handshake file that follows Apply and disappears
// on destruction; dead instances can be pruned.
void instanceRegistry() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    clearDirectory(L"pf-instances-test");
    {
        Harness first;
        pfvr::IFrcControl *control = nullptr;
        check(first.filter->QueryInterface(pfvr::frcControlId,
                                           reinterpret_cast<void **>(&control)),
              "registry control");
        pfvr::FrcActiveV1 active{};
        active.size = 0;
        check(control->GetActive(&active), "registry active");
        auto records = pfvr::listInstances();
        require(records.size() == 1, "one instance file after construction");
        require(records[0].pid == GetCurrentProcessId() &&
                    records[0].instanceId == active.config.instanceId &&
                    records[0].revision == active.revision,
                "instance file matches the active config");

        pfvr::FrcConfigV1 config = active.config;
        config.size = sizeof(config);
        config.instanceId = active.config.instanceId;
        config.expectedRevision = active.revision;
        config.radius = active.config.radius == 8 ? 7 : active.config.radius + 1;
        pfvr::FrcValidationV1 validation{};
        std::uint32_t preview = 0;
        check(control->BeginPreview(&config, &validation, &preview), "registry preview");
        pfvr::FrcApplyV1 applied{};
        check(control->Apply(preview, &applied), "registry apply");
        require(applied.ok == 1, "registry hot apply succeeds");
        pfvr::FrcActiveV1 updated{};
        updated.size = 0;
        check(control->GetActive(&updated), "registry updated active");
        records = pfvr::listInstances();
        require(records.size() == 1 && records[0].revision == updated.revision,
                "instance file follows the apply revision");

        {
            Harness second;
            pfvr::IFrcControl *secondControl = nullptr;
            check(second.filter->QueryInterface(pfvr::frcControlId,
                                                reinterpret_cast<void **>(&secondControl)),
                  "second registry control");
            pfvr::FrcActiveV1 secondActive{};
            secondActive.size = 0;
            check(secondControl->GetActive(&secondActive), "second registry active");
            const auto both = pfvr::listInstances();
            require(both.size() == 2, "two instances are visible");
            require(both[0].instanceId != both[1].instanceId, "instance ids are distinct");
            secondControl->Release();
            check(second.filter->Stop(), "stop second registry filter");
        }
        require(pfvr::listInstances().size() == 1, "destroyed instance file is removed");

        pfvr::InstanceRecord dead{};
        dead.pid = 999999;
        dead.instanceId = 0xdeadbeef;
        dead.revision = 7;
        require(pfvr::writeInstance(dead), "dead instance record written");
        require(pfvr::listInstances().size() == 2, "dead instance is listed");
        require(pfvr::pruneInstances() >= 1, "dead instance is pruned");
        require(pfvr::listInstances().size() == 1, "live instance survives pruning");
        control->Release();
        check(first.filter->Stop(), "stop registry filter");
    }
    require(pfvr::listInstances().empty(), "all instance files removed after destruction");
    clearDirectory(L"pf-instances-test");
}

// CP-03: the read-only named-pipe channel answers active/health/osd and closes
// when the instance stops.
void controlChannel() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    const std::uint32_t pid = GetCurrentProcessId();
    std::uint64_t instanceId = 0;
    {
        Harness harness;
        harness.push(64, 0);
        harness.push(64, 416667);
        pfvr::IFrcControl *control = nullptr;
        check(harness.filter->QueryInterface(pfvr::frcControlId,
                                             reinterpret_cast<void **>(&control)),
              "channel control interface");
        pfvr::FrcActiveV1 active{};
        active.size = 0;
        check(control->GetActive(&active), "channel active");
        instanceId = active.config.instanceId;
        pfvr::ChannelResponse response{};
        require(pfvr::channelQuery(pid, instanceId, pfvr::channelGetActive, response),
                "channel answers GetActive");
        require(response.status == 0 && response.active.revision == active.revision,
                "channel active matches the filter");
        require(pfvr::channelQuery(pid, instanceId, pfvr::channelGetHealth, response) &&
                    response.status == 0 && response.health.fallbackActive == 0,
                "channel answers GetHealth");
        require(pfvr::channelQuery(pid, instanceId, pfvr::channelGetOsd, response) &&
                    response.status == 0 && response.osd.enabled == 0,
                "channel answers GetOsdState");
        require(pfvr::channelQuery(pid, instanceId, pfvr::channelGetDiag, response) &&
                    response.status == 0 && response.segments >= 1,
                "channel answers diagnostic counts");
        require(pfvr::channelQuery(pid, instanceId, pfvr::channelGetAlgo, response) &&
                    response.status == 0 && (response.algo.valid & 1) != 0,
                "channel answers the algorithm snapshot");
        require((response.algo.valid & 32) == 0, "ROI freeze stays unsupported");
        pfvr::ChannelSession session;
        require(session.open(pid, instanceId), "diagnostic session opens");
        pfvr::ChannelResponse exported{};
        require(session.exportDiagnostics(0, exported) && exported.path[0] != 0,
                "channel exports JSON diagnostics");
        require(GetFileAttributesW(exported.path) != INVALID_FILE_ATTRIBUTES,
                "diagnostic JSON file exists");
        {
            HANDLE file = CreateFileW(exported.path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            char text[4096]{};
            DWORD read = 0;
            const BOOL ok = file != INVALID_HANDLE_VALUE &&
                            ReadFile(file, text, sizeof(text) - 1, &read, nullptr);
            if (file != INVALID_HANDLE_VALUE)
                CloseHandle(file);
            require(ok && strstr(text, "segments") != nullptr,
                    "diagnostic JSON contains segments");
        }
        DeleteFileW(exported.path);
        require(session.exportDiagnostics(1, exported) && exported.path[0] != 0,
                "channel exports CSV diagnostics");
        {
            HANDLE file = CreateFileW(exported.path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            char text[4096]{};
            DWORD read = 0;
            const BOOL ok = file != INVALID_HANDLE_VALUE &&
                            ReadFile(file, text, sizeof(text) - 1, &read, nullptr);
            if (file != INVALID_HANDLE_VALUE)
                CloseHandle(file);
            require(ok && strstr(text, "start_ms") != nullptr, "diagnostic CSV has a header");
        }
        DeleteFileW(exported.path);
        session.close();
        require(pfvr::channelQuery(pid, instanceId, 99, response) && response.status != 0,
                "unknown channel command is rejected");
        control->Release();
        check(harness.filter->Stop(), "stop channel filter");
    }
    pfvr::ChannelResponse closed{};
    require(!pfvr::channelQuery(pid, instanceId, pfvr::channelGetActive, closed),
            "channel closes with the stopped instance");
}

// CP-03: a channel session can preview/apply, and closing it cancels any
// preview it did not commit.
void controlChannelWrites() {
    _putenv_s("POLARISFLOW_FRC", "1");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    Harness harness;
    pfvr::IFrcControl *control = nullptr;
    check(harness.filter->QueryInterface(pfvr::frcControlId,
                                         reinterpret_cast<void **>(&control)),
          "write channel control");
    const std::uint32_t pid = GetCurrentProcessId();
    pfvr::FrcActiveV1 initial{};
    initial.size = 0;
    check(control->GetActive(&initial), "write channel active");
    const std::uint64_t instanceId = initial.config.instanceId;

    pfvr::ChannelSession session;
    require(session.open(pid, instanceId), "write channel opens");
    pfvr::ChannelResponse query{};
    require(session.query(pfvr::channelGetActive, query), "write channel query");
    pfvr::FrcConfigV1 config = query.active.config;
    config.size = sizeof(config);
    config.expectedRevision = query.active.revision;
    config.radius = config.radius == 8 ? 7 : config.radius + 1;
    pfvr::FrcValidationV1 validation{};
    std::uint32_t preview = 0;
    require(session.beginPreview(config, validation, preview) && preview != 0,
            "channel opens a preview");
    session.close(); // drop the connection without applying
    Sleep(120);

    pfvr::ChannelSession next;
    require(next.open(pid, instanceId), "write channel reopens");
    pfvr::FrcApplyV1 stale{};
    require(!next.apply(preview, stale), "disconnect cancels the uncommitted preview");

    const std::uint32_t targetRadius = config.radius;
    pfvr::FrcValidationV1 secondValidation{};
    std::uint32_t secondPreview = 0;
    require(next.beginPreview(config, secondValidation, secondPreview) && secondPreview != 0,
            "second preview opens");
    pfvr::FrcApplyV1 applied{};
    require(next.apply(secondPreview, applied), "channel apply succeeds");
    pfvr::FrcActiveV1 updated{};
    updated.size = 0;
    check(control->GetActive(&updated), "write channel updated");
    require(updated.revision == applied.revision && updated.config.radius == targetRadius,
            "channel apply updates the active config");

    pfvr::FrcConfigV1 invalid = query.active.config;
    invalid.size = sizeof(invalid);
    invalid.expectedRevision = updated.revision;
    invalid.radius = 99;
    pfvr::FrcValidationV1 invalidValidation{};
    std::uint32_t invalidPreview = 0;
    require(!next.beginPreview(invalid, invalidValidation, invalidPreview) &&
                invalidValidation.ok == 0,
            "invalid config is rejected over the channel");
    next.close();
    control->Release();
    check(harness.filter->Stop(), "stop write channel filter");
}
} // namespace

int main() {
    check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), "COM initialization");
    _putenv_s("POLARISFLOW_CONFIG_PATH", "pf-config-test.bin");
    DeleteFileW(L"pf-config-test.bin");
    _putenv_s("POLARISFLOW_INSTANCE_DIR", "pf-instances-test");
    clearDirectory(L"pf-instances-test");
    _putenv_s("POLARISFLOW_DIAG_DIR", ".");
    passthroughGraph();
    interpolationGraph();
    flushGraph();
    fractionalRate();
    paddedInput();
    seekOffset();
    tenBitPassthrough();
    segmentSwitch();
    flushDuringDelivery();
    rejectionStopsSending();
    timingFormula();
    timestampRecovery();
    variableIntervalsFallback();
    missingStampInsideSegment();
    eosAfterRejection();
    snapshotApi();
    diagnosticsApi();
    diagnosticsReplay();
    perfApi();
    pairStatistics();
    algoApi();
    controlApi();
    controlHealth();
    persistence();
    pageDraftController();
    pageWindow();
    instanceRegistry();
    controlChannel();
    controlChannelWrites();
    CoUninitialize();
    _putenv_s("POLARISFLOW_FRC", "");
    _putenv_s("POLARISFLOW_FRC_GPU", "");
    std::puts("pass");
    return 0;
}
