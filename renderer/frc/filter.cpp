// DirectShow transform filter: NV12 in, NV12 out, 24/30 -> 60.
// Passthrough by default; POLARISFLOW_FRC=1 enables interpolation.
#include "frc/filter.hpp"
#include "frc/pipeline.hpp"
#include "frc/timing.hpp"
#include "frc/osd.hpp"
#include "frc/osd_thread.hpp"
#include "frc/page_draft.hpp"
#include "frc/instance_registry.hpp"
#include "frc/saved_config.hpp"
#include "frc/control_channel.hpp"
#include "ids.hpp"
#include "polaris/flow.hpp"
#ifdef PF_VULKAN
#include "polaris/vulkan.hpp"
#endif
#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <amvideo.h>
#include <dvdmedia.h>
#include <memory>
#include <mutex>
#include <new>
#include <olectl.h>
#include <string>
#include <strsafe.h>
#include <thread>
#include <vector>

namespace {
using namespace polaris;

using pfvr::SavedConfig;
using pfvr::loadSavedConfig;
using pfvr::storeSavedConfig;

enum class SinkResult { Delivered, Rejected, Failed, Cancelled };

// MPC-VR's filter control interface (Include/FilterInterfaces.h). Only the
// prefix up to Flt_SetBool is declared; the vtable order matches the vendor
// header so the call is safe without linking against the submodule.
constexpr GUID iidExFilterConfig = {
    0x37cbdf10, 0xd65e, 0x4e5a, {0x8f, 0x37, 0x40, 0xe0, 0xc8, 0xea, 0x16, 0x95}};
struct IExFilterConfigLike : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Flt_GetBool(LPCSTR, bool *) = 0;
    virtual HRESULT STDMETHODCALLTYPE Flt_GetInt(LPCSTR, int *) = 0;
    virtual HRESULT STDMETHODCALLTYPE Flt_GetInt64(LPCSTR, __int64 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE Flt_GetDouble(LPCSTR, double *) = 0;
    virtual HRESULT STDMETHODCALLTYPE Flt_GetString(LPCSTR, LPWSTR *, unsigned *) = 0;
    virtual HRESULT STDMETHODCALLTYPE Flt_GetBin(LPCSTR, LPVOID *, unsigned *) = 0;
    virtual HRESULT STDMETHODCALLTYPE Flt_SetBool(LPCSTR, bool) = 0;
};

constexpr GUID iidQualProp = {
    0x1bd0ecb0, 0xf8e2, 0x11ce, {0xaa, 0xc6, 0x00, 0x20, 0xaf, 0x0b, 0x99, 0xa3}};

// Players look external filters up by pin name; "In"/"Out" is what ffdshow and
// most transform filters use, and PotPlayer appears to expect it.
constexpr wchar_t pinIn[] = L"In";
constexpr wchar_t pinOut[] = L"Out";
#ifdef PF_RENDERER_MODE
// Stand-in for MPC-VR: report its identity so the player keeps its renderer
// path (HDR handling, events, fullscreen) working.
constexpr wchar_t filterName[] = L"MPC Video Renderer";
#else
constexpr wchar_t filterName[] = L"PolarisFlow FRC";
#endif
std::atomic<long> live{0};

// Debug-only event recorder for audio/video sync work. The stream thread only
// appends to a fixed ring buffer; the file is written on Stop/EOS/teardown.
// Enabled with POLARISFLOW_FRC_DEBUG=1 so release playback pays nothing.
namespace {
enum TraceCode : int {
    traceRun = 1,
    traceClock,
    traceBeginFlush,
    traceEndFlush,
    traceSegment,
    traceSample,
    tracePace,
    traceDeliver,
    traceReceive,
    tracePresent,
    traceLate,
    traceStop,
    traceEndOfStream,
};
struct TraceEvent {
    int code = 0;
    long long a = 0, b = 0, c = 0, d = 0;
};
class Trace {
    static constexpr unsigned capacity = 8192;
    std::atomic<unsigned> count_{0};
    std::atomic<unsigned> dropped_{0};
    std::atomic<unsigned> instances_{0};
    TraceEvent events_[capacity];
    std::atomic<bool> enabled_{false};

  public:
    Trace() {
        const char *env = std::getenv("POLARISFLOW_FRC_DEBUG");
        enabled_ = env && *env && *env != '0';
    }
    bool enabled() const { return enabled_; }
    unsigned nextInstance() { return ++instances_; }
    void add(int code, long long a = 0, long long b = 0, long long c = 0, long long d = 0) {
        if (!enabled_)
            return;
        const unsigned index = count_.fetch_add(1);
        if (index >= capacity) {
            ++dropped_;
            return;
        }
        events_[index] = TraceEvent{code, a, b, c, d};
    }
    void flush();
};

const wchar_t *traceName(int code) {
    switch (code) {
    case traceRun: return L"run";
    case traceClock: return L"clock";
    case traceBeginFlush: return L"begin_flush";
    case traceEndFlush: return L"end_flush";
    case traceSegment: return L"segment";
    case traceSample: return L"sample";
    case tracePace: return L"pace";
    case traceDeliver: return L"deliver";
    case traceReceive: return L"receive";
    case tracePresent: return L"present";
    case traceLate: return L"late";
    case traceStop: return L"stop";
    case traceEndOfStream: return L"eos";
    default: return L"other";
    }
}

Trace &trace() {
    static Trace instance;
    return instance;
}

// Coarse luma sample of an NV12 frame: 64 evenly spaced Y bytes.
long long lumaMean(View bytes) {
    if (bytes.size() < 1024)
        return 0;
    const std::size_t step = bytes.size() / 64;
    long long sum = 0;
    for (std::size_t i = 0; i < 64; ++i)
        sum += bytes[i * step];
    return sum / 64;
}

void Trace::flush() {
    if (!enabled_)
        return;
    wchar_t path[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, path))
        return;
    StringCchCatW(path, MAX_PATH, L"PolarisFlowFRC-sync.log");
    FILE *stream = nullptr;
    if (_wfopen_s(&stream, path, L"a, ccs=UTF-8") != 0 || !stream)
        return;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    std::fwprintf(stream, L"# session %04u-%02u-%02u %02u:%02u:%02u pid=%lu events=%u dropped=%u\n",
                  now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
                  static_cast<unsigned long>(GetCurrentProcessId()), count_.load(),
                  dropped_.load());
    const unsigned total = std::min(count_.load(), capacity);
    for (unsigned i = 0; i < total; ++i) {
        const TraceEvent &event = events_[i];
        std::fwprintf(stream, L"%ls %lld %lld %lld %lld %lld\n", traceName(event.code), event.a,
                      event.b, event.c, event.d, static_cast<long long>(i));
    }
    std::fclose(stream);
    count_ = 0;
    dropped_ = 0;
}
} // namespace

std::wstring widen(const char *text) {
    if (!text)
        return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (size <= 1)
        return {};
    std::wstring out(std::size_t(size - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, out.data(), size);
    return out;
}

// A rejected connection is otherwise invisible in the player; record the type.
void noteRejectedType(const AM_MEDIA_TYPE *type) {
    wchar_t path[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, path))
        return;
    StringCchCatW(path, MAX_PATH, L"PolarisFlowFRC-play.log");
    FILE *file = nullptr;
    if (_wfopen_s(&file, path, L"a, ccs=UTF-8") != 0 || !file)
        return;
    if (!type) {
        std::fwprintf(file, L"reject: null media type\n");
    } else {
        int width = 0, height = 0, image = 0;
        if (type->pbFormat && type->cbFormat >= sizeof(VIDEOINFOHEADER)) {
            const auto *header = reinterpret_cast<const VIDEOINFOHEADER *>(type->pbFormat);
            width = int(header->bmiHeader.biWidth);
            height = int(header->bmiHeader.biHeight);
            image = int(header->bmiHeader.biSizeImage);
        }
        std::fwprintf(file,
                      L"reject: major=%08lX subtype=%08lX format=%08lX cb=%lu "
                      L"size=%dx%d image=%d\n",
                      type->majortype.Data1, type->subtype.Data1, type->formattype.Data1,
                      static_cast<unsigned long>(type->cbFormat), width, height, image);
    }
    std::fclose(file);
}

// One line per graph build: tells us whether interpolation was actually enabled.
void noteStart(bool interpolation, const std::wstring &backend, Rate source, Rate target,
               int stride, int width, int height) {
    wchar_t path[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, path))
        return;
    StringCchCatW(path, MAX_PATH, L"PolarisFlowFRC-play.log");
    FILE *file = nullptr;
    if (_wfopen_s(&file, path, L"a, ccs=UTF-8") != 0 || !file)
        return;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    std::fwprintf(file,
                  L"%04u-%02u-%02u %02u:%02u:%02u start: interpolation=%ls backend=%ls "
                  L"rate=%d/%d->%d/%d size=%dx%d stride=%d\n",
                  now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
                  interpolation ? L"on" : L"off", backend.c_str(), source.num, source.den,
                  target.num, target.den, width, height, stride);
    std::fclose(file);
}

void noteEvent(const wchar_t *text) {
    std::fwprintf(stderr, L"frc: %ls\n", text);
    std::fflush(stderr);
    wchar_t path[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, path))
        return;
    StringCchCatW(path, MAX_PATH, L"PolarisFlowFRC-play.log");
    FILE *file = nullptr;
    if (_wfopen_s(&file, path, L"a, ccs=UTF-8") != 0 || !file)
        return;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    std::fwprintf(file, L"%04u-%02u-%02u %02u:%02u:%02u %ls\n", now.wYear, now.wMonth, now.wDay,
                  now.wHour, now.wMinute, now.wSecond, text);
    std::fclose(file);
}

void noteConnect(const wchar_t *stage, HRESULT hr) {
    wchar_t line[200]{};
    StringCchPrintfW(line, 200, L"connect: %ls hr=0x%08lX", stage,
                     static_cast<unsigned long>(hr));
    noteEvent(line);
}

struct Format {
    Size size{0, 0};
    int stride = 0; // bytes per plane row; >= size.width when the decoder pads
    int bytesPerSample = 1; // 1 for NV12, 2 for P010/P016
    int bits = 8;
    bool valid = false;
    int packed() const { return size.bytes() * bytesPerSample; }
    int buffer() const { return stride * size.height * 3 / 2; }
    bool padded() const { return stride != size.width * bytesPerSample; }
};

bool parseFormat(const AM_MEDIA_TYPE *type, Format &out, Rate &source) {
    out = {};
    if (!type || type->majortype != MEDIATYPE_Video)
        return false;
    int bpp = 0;
    if (type->subtype == MEDIASUBTYPE_NV12)
        bpp = 1;
    else if (type->subtype == pfvr::subtypeP010 || type->subtype == pfvr::subtypeP016)
        bpp = 2;
    if (!bpp)
        return false;
    VIDEOINFOHEADER header{};
    if (type->formattype == FORMAT_VideoInfo && type->pbFormat &&
        type->cbFormat >= sizeof(VIDEOINFOHEADER)) {
        header = *reinterpret_cast<const VIDEOINFOHEADER *>(type->pbFormat);
    } else if (type->formattype == FORMAT_VideoInfo2 && type->pbFormat &&
               type->cbFormat >= sizeof(VIDEOINFOHEADER2)) {
        const auto *wide = reinterpret_cast<const VIDEOINFOHEADER2 *>(type->pbFormat);
        header.bmiHeader = wide->bmiHeader;
        header.AvgTimePerFrame = wide->AvgTimePerFrame;
    } else {
        return false;
    }
    try {
        const Size size{int(header.bmiHeader.biWidth), int(header.bmiHeader.biHeight)};
        int stride = size.width * bpp;
        const int image = int(header.bmiHeader.biSizeImage);
        if (image > 0) {
            const int rows = size.height * 3 / 2;
            if (!rows || image % rows)
                return false;
            stride = image / rows;
        }
        if (stride < size.width * bpp || stride % 2)
            return false;
        out.size = size;
        out.stride = stride;
        out.bytesPerSample = bpp;
        out.bits = bpp == 1 ? 8 : (type->subtype == pfvr::subtypeP010 ? 10 : 16);
        out.valid = true;
    } catch (...) {
        return false;
    }
    const double average = double(header.AvgTimePerFrame);
    // Keep the common fractional rates exact instead of rounding to 24/30 fps.
    static const struct {
        double fps;
        Rate rate;
    } known[] = {
        {24000.0 / 1001.0, {24000, 1001}}, {24, {24, 1}},   {25, {25, 1}},
        {30000.0 / 1001.0, {30000, 1001}}, {30, {30, 1}},   {48, {48, 1}},
        {50, {50, 1}},                     {60000.0 / 1001.0, {60000, 1001}}, {60, {60, 1}},
    };
    source = {24, 1};
    if (average > 0) {
        const double fps = 10000000.0 / average;
        source = {int(std::lround(fps)), 1};
        for (const auto &entry : known) {
            if (std::abs(fps - entry.fps) < 0.01) {
                source = entry.rate;
                break;
            }
        }
    }
    return true;
}

class Filter;

// Minimal empty enumerator: the graph negotiates through QueryAccept.
class EmptyTypes final : public IEnumMediaTypes {
    std::atomic<ULONG> refs_{1};
    ~EmptyTypes() = default;

  public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IEnumMediaTypes)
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
    HRESULT STDMETHODCALLTYPE Next(ULONG, AM_MEDIA_TYPE **, ULONG *fetched) override {
        if (fetched)
            *fetched = 0;
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG) override { return S_FALSE; }
    HRESULT STDMETHODCALLTYPE Reset() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Clone(IEnumMediaTypes **out) override {
        if (!out)
            return E_POINTER;
        *out = new (std::nothrow) EmptyTypes;
        return *out ? S_OK : E_OUTOFMEMORY;
    }
};

AM_MEDIA_TYPE *cloneType(const AM_MEDIA_TYPE *type) {
    if (!type)
        return nullptr;
    auto *copy = static_cast<AM_MEDIA_TYPE *>(CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
    if (!copy)
        return nullptr;
    *copy = *type;
    copy->pbFormat = nullptr;
    copy->cbFormat = 0;
    if (type->pbFormat && type->cbFormat) {
        copy->pbFormat = static_cast<BYTE *>(CoTaskMemAlloc(type->cbFormat));
        if (!copy->pbFormat) {
            CoTaskMemFree(copy);
            return nullptr;
        }
        std::memcpy(copy->pbFormat, type->pbFormat, type->cbFormat);
        copy->cbFormat = type->cbFormat;
    }
    return copy;
}

void freeType(AM_MEDIA_TYPE *type) {
    if (!type)
        return;
    if (type->pbFormat)
        CoTaskMemFree(type->pbFormat);
    CoTaskMemFree(type);
}

// Enumerates the type the filter already agreed on, so IGraphBuilder::Connect can
// find a candidate instead of giving up on an empty list.
class OneType final : public IEnumMediaTypes {
    std::atomic<ULONG> refs_{1};
    AM_MEDIA_TYPE *type_;
    ULONG next_ = 0;
    ~OneType() {
        freeType(type_);
    }

  public:
    explicit OneType(const AM_MEDIA_TYPE *type) : type_(cloneType(type)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IEnumMediaTypes)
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
    HRESULT STDMETHODCALLTYPE Next(ULONG count, AM_MEDIA_TYPE **types, ULONG *fetched) override {
        std::fprintf(stderr, "trace: OneType::Next count=%lu\n", static_cast<unsigned long>(count));
        std::fflush(stderr);
        if (!types)
            return E_POINTER;
        if (fetched)
            *fetched = 0;
        if (next_ || count == 0)
            return S_FALSE;
        // Some callers walk the whole requested array instead of `fetched`.
        for (ULONG i = 1; i < count; ++i)
            types[i] = nullptr;
        types[0] = cloneType(type_);
        std::fprintf(stderr, "trace: Next cloned=%p\n", static_cast<void *>(types[0]));
        std::fflush(stderr);
        if (!types[0])
            return E_OUTOFMEMORY;
        if (fetched)
            *fetched = 1;
        next_ = 1;
        // S_OK only when the caller's request was fully satisfied.
        return count == 1 ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG count) override {
        next_ = count ? 1 : next_;
        return count ? S_FALSE : S_OK;
    }
    HRESULT STDMETHODCALLTYPE Reset() override {
        next_ = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(IEnumMediaTypes **out) override {
        if (!out)
            return E_POINTER;
        auto *copy = new (std::nothrow) OneType(type_);
        if (!copy)
            return E_OUTOFMEMORY;
        copy->next_ = next_;
        *out = copy;
        return S_OK;
    }
};

class PinBase : public IPin {
  public:
    PinBase(Filter *owner, PIN_DIRECTION dir, const wchar_t *name)
        : owner_(owner), dir_(dir), name_(name) {
        ++live;
    }
        virtual ~PinBase() {
        freeType();
        --live;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        auto left = refs_.fetch_sub(1) - 1;
        if (!left)
            delete this;
        return left;
    }

    HRESULT STDMETHODCALLTYPE Connect(IPin *other, const AM_MEDIA_TYPE *type) override;
    HRESULT STDMETHODCALLTYPE ReceiveConnection(IPin *other, const AM_MEDIA_TYPE *type) override;
    HRESULT STDMETHODCALLTYPE Disconnect() override;
    HRESULT STDMETHODCALLTYPE ConnectedTo(IPin **pin) override;
    HRESULT STDMETHODCALLTYPE ConnectionMediaType(AM_MEDIA_TYPE *type) override;
    HRESULT STDMETHODCALLTYPE QueryPinInfo(PIN_INFO *info) override;
    HRESULT STDMETHODCALLTYPE QueryDirection(PIN_DIRECTION *dir) override;
    HRESULT STDMETHODCALLTYPE QueryId(LPWSTR *id) override;
    HRESULT STDMETHODCALLTYPE QueryAccept(const AM_MEDIA_TYPE *type) override {
        Format format;
        Rate source;
        if (parseFormat(type, format, source)) {
            noteEvent(L"query: QueryAccept ok");
            return S_OK;
        }
        noteRejectedType(type);
        noteEvent(L"query: QueryAccept rejected");
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE EnumMediaTypes(IEnumMediaTypes **out) override;
    HRESULT STDMETHODCALLTYPE QueryInternalConnections(IPin **, ULONG *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE EndOfStream() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE BeginFlush() override;
    HRESULT STDMETHODCALLTYPE EndFlush() override;
    HRESULT STDMETHODCALLTYPE NewSegment(REFERENCE_TIME, REFERENCE_TIME, double) override;

    virtual HRESULT connectDownstream(IPin *other, const AM_MEDIA_TYPE *type) {
        return E_UNEXPECTED;
    }
    virtual HRESULT connectUpstream(IPin *other, const AM_MEDIA_TYPE *type) {
        return E_UNEXPECTED;
    }

    Filter *owner() const { return owner_; }
    IPin *peer() const { return peer_; }
    const AM_MEDIA_TYPE *mediaType() const { return type_; }
    bool connected() const { return peer_ != nullptr; }
    void attach(IPin *peer, const AM_MEDIA_TYPE *type);

  protected:
    void freeType();

    Filter *owner_;
    PIN_DIRECTION dir_;
    const wchar_t *name_;
    std::atomic<ULONG> refs_{1};
    IPin *peer_ = nullptr;
    AM_MEDIA_TYPE *type_ = nullptr;
};

class InputPin final : public PinBase, public IMemInputPin {
  public:
    ULONG STDMETHODCALLTYPE AddRef() override { return PinBase::AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override { return PinBase::Release(); }
    explicit InputPin(Filter *owner) : PinBase(owner, PINDIR_INPUT, pinIn) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override;
    HRESULT STDMETHODCALLTYPE Connect(IPin *other, const AM_MEDIA_TYPE *type) override {
        return connectUpstream(other, type);
    }
    HRESULT STDMETHODCALLTYPE connectUpstream(IPin *other, const AM_MEDIA_TYPE *type) override;
    HRESULT STDMETHODCALLTYPE EndOfStream() override;
    HRESULT STDMETHODCALLTYPE GetAllocator(IMemAllocator **out) override;
        HRESULT STDMETHODCALLTYPE NotifyAllocator(IMemAllocator *allocator, BOOL) override {
            if (allocator) {
                allocator->AddRef();
                if (allocator_)
                    allocator_->Release();
                allocator_ = allocator;
            }
            return S_OK;
        }
        ~InputPin() {
            if (allocator_)
                allocator_->Release();
        }
        IMemAllocator *allocator_ = nullptr;
    HRESULT STDMETHODCALLTYPE GetAllocatorRequirements(ALLOCATOR_PROPERTIES *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Receive(IMediaSample *sample) override;
    HRESULT STDMETHODCALLTYPE ReceiveMultiple(IMediaSample **samples, long count,
                                              long *processed) override {
        long done = 0;
        while (done < count) {
            const HRESULT hr = Receive(samples[done]);
            if (FAILED(hr))
                break;
            ++done;
        }
        if (processed)
            *processed = done;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ReceiveCanBlock() override { return S_FALSE; }
};

class OutputPin final : public PinBase {
  public:
    explicit OutputPin(Filter *owner) : PinBase(owner, PINDIR_OUTPUT, pinOut) {}
    HRESULT STDMETHODCALLTYPE Connect(IPin *other, const AM_MEDIA_TYPE *type) override {
        return connectDownstream(other, type);
    }
    HRESULT STDMETHODCALLTYPE ReceiveConnection(IPin *, const AM_MEDIA_TYPE *) override {
        return E_UNEXPECTED;
    }
    // Before the pin is connected some renderers ask the sender what format it
    // will produce; the definition reports the type negotiated upstream.
    HRESULT STDMETHODCALLTYPE ConnectionMediaType(AM_MEDIA_TYPE *type) override;
    HRESULT STDMETHODCALLTYPE connectDownstream(IPin *other, const AM_MEDIA_TYPE *type) override;
    HRESULT STDMETHODCALLTYPE Disconnect() override;
    HRESULT STDMETHODCALLTYPE QueryAccept(const AM_MEDIA_TYPE *type) override {
        Format format;
        Rate source;
        if (parseFormat(type, format, source))
            return S_OK;
        noteRejectedType(type);
        return S_FALSE;
    }

    SinkResult deliver(View bytes, REFERENCE_TIME start, REFERENCE_TIME end, std::uint64_t gen,
                       bool preroll = false, bool discontinuity = false);
    SinkResult forward(IMediaSample *sample, std::uint64_t gen);
    HRESULT forwardFlush(bool begin) {
        IPin *downstream = peer();
        if (!downstream)
            return VFW_E_NOT_CONNECTED;
        return begin ? downstream->BeginFlush() : downstream->EndFlush();
    }
    HRESULT forwardNewSegment(REFERENCE_TIME start, REFERENCE_TIME stop, double rate) {
        IPin *downstream = peer();
        return downstream ? downstream->NewSegment(start, stop, rate) : VFW_E_NOT_CONNECTED;
    }
    void beginStream();
    void endStream();
    void setGeometry(int width, int height, int stride) {
        width_ = width;
        height_ = height;
        stride_ = stride;
    }

  private:
    IMemInputPin *sink_ = nullptr;
    IMemAllocator *allocator_ = nullptr;
    int width_ = 0, height_ = 0, stride_ = 0;
    bool deliveryLogged_ = false;
};

enum DiagEventType : std::uint32_t {
    diagSegmentBegin = 1,
    diagSegmentEnd,
    diagFlushBegin,
    diagFlushEnd,
    diagReject,
    diagFailure,
    diagCancel,
    diagLate,
    diagMark,
    diagStop,
    diagEndOfStream,
};
struct DiagEvent {
    std::uint64_t qpcMs = 0;
    std::uint32_t type = 0;
    std::int64_t a = 0, b = 0;
};
struct DiagRecord {
    std::uint32_t reason = 0;
    std::uint64_t t0 = 0, t1 = 0;
    pfvr::FrcSegmentV1 segment{};
    std::vector<DiagEvent> events;
};

class Filter final : public IBaseFilter,
                     public pfvr::IFrcSnapshot,
                     public pfvr::IFrcDiag,
                     public pfvr::IFrcPerf,
                     public pfvr::IFrcAlgo,
                     public pfvr::IFrcControl {
  public:
    Filter();
    ~Filter();

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        auto left = refs_.fetch_sub(1) - 1;
        if (!left)
            delete this;
        return left;
    }
        HRESULT STDMETHODCALLTYPE GetClassID(CLSID *cls) override {
            if (!cls)
                return E_POINTER;
#ifdef PF_RENDERER_MODE
            *cls = pfvr::rendererId;
#else
            *cls = pfvr::frcId;
#endif
            return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Stop() override;
    HRESULT STDMETHODCALLTYPE Pause() override;
    HRESULT STDMETHODCALLTYPE Run(REFERENCE_TIME) override;
    HRESULT STDMETHODCALLTYPE GetState(DWORD, FILTER_STATE *state) override;
    HRESULT STDMETHODCALLTYPE SetSyncSource(IReferenceClock *clock) override;
    HRESULT STDMETHODCALLTYPE GetSyncSource(IReferenceClock **clock) override;
    HRESULT STDMETHODCALLTYPE EnumPins(IEnumPins **out) override;
    HRESULT STDMETHODCALLTYPE FindPin(LPCWSTR id, IPin **pin) override;
    HRESULT STDMETHODCALLTYPE QueryFilterInfo(FILTER_INFO *info) override;
    HRESULT STDMETHODCALLTYPE JoinFilterGraph(IFilterGraph *graph, LPCWSTR name) override;
    HRESULT STDMETHODCALLTYPE QueryVendorInfo(LPWSTR *info) override {
        if (info)
            *info = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Read(pfvr::FrcSnapshotV1 *out) override;
    HRESULT STDMETHODCALLTYPE GetTimeline(pfvr::FrcSegmentV1 *segments, std::uint32_t capacity,
                                          std::uint32_t *count, std::uint32_t *total) override;
    HRESULT STDMETHODCALLTYPE GetTimelineText(std::uint32_t format, wchar_t *buffer,
                                              std::uint32_t chars,
                                              std::uint32_t *required) override;
    HRESULT STDMETHODCALLTYPE GetRecordCount(std::uint32_t *count) override;
    HRESULT STDMETHODCALLTYPE GetRecordInfo(std::uint32_t index,
                                            pfvr::FrcRecordInfoV1 *info) override;
    HRESULT STDMETHODCALLTYPE GetRecordText(std::uint32_t index, std::uint32_t format,
                                            wchar_t *buffer, std::uint32_t chars,
                                            std::uint32_t *required) override;
    HRESULT STDMETHODCALLTYPE GetRecordReplayText(std::uint32_t index, wchar_t *buffer,
                                                  std::uint32_t chars,
                                                  std::uint32_t *required) override;
    HRESULT STDMETHODCALLTYPE MarkNow() override;
    HRESULT STDMETHODCALLTYPE Read(pfvr::FrcPerfSnapshotV1 *out) override;
    HRESULT STDMETHODCALLTYPE Read(pfvr::FrcAlgoSnapshotV1 *out) override;
    HRESULT STDMETHODCALLTYPE GetCapabilities(pfvr::FrcStageDescriptorV1 *stages,
                                              std::uint32_t capacity, std::uint32_t *count,
                                              std::uint32_t *total) override;
    HRESULT STDMETHODCALLTYPE GetActive(pfvr::FrcActiveV1 *out) override;
    HRESULT STDMETHODCALLTYPE Validate(const pfvr::FrcConfigV1 *config,
                                       pfvr::FrcValidationV1 *result) override;
    HRESULT STDMETHODCALLTYPE BeginPreview(const pfvr::FrcConfigV1 *config,
                                           pfvr::FrcValidationV1 *result,
                                           std::uint32_t *previewId) override;
    HRESULT STDMETHODCALLTYPE Apply(std::uint32_t previewId,
                                    pfvr::FrcApplyV1 *result) override;
    HRESULT STDMETHODCALLTYPE Cancel(std::uint32_t previewId) override;
    HRESULT STDMETHODCALLTYPE GetHealth(pfvr::FrcHealthV1 *out) override;
    HRESULT STDMETHODCALLTYPE SaveForNextLaunch(const pfvr::FrcConfigV1 *config,
                                                pfvr::FrcApplyV1 *result) override;
    HRESULT STDMETHODCALLTYPE GetOsdState(pfvr::FrcOsdStateV1 *out) override;

    HRESULT onSample(IMediaSample *sample);
    HRESULT onEndOfStream();
    void onFlush(bool begin);
    void onNewSegment(REFERENCE_TIME start, REFERENCE_TIME stop, double rate);
    HRESULT configure(const AM_MEDIA_TYPE *type);
    void counters(pfvr::FrcCounters &out) const;
    void logProgress();
    REFERENCE_TIME sourceSpan() const;
    void resetTimeline();
    void deliverBatch(std::vector<std::pair<REFERENCE_TIME, Frame>> &outputs, std::uint64_t gen,
                      REFERENCE_TIME span);
    void autoWire();
    bool tryAutoWireOnce();
#ifdef PF_RENDERER_MODE
    HRESULT ensureInner();
    HRESULT findInnerInput();
    void forwardState(FILTER_STATE state);
    void pace(REFERENCE_TIME media, std::uint64_t gen);
    void ensureDestination();
    void applyInnerOptions();
    void updateOsd();
#endif
    bool cancelled(std::uint64_t gen) const {
        return flushing_.load() || generation_.load() != gen;
    }
    void count(SinkResult result) {
        switch (result) {
        case SinkResult::Delivered: ++framesOut_; break;
        case SinkResult::Rejected:
            ++rejected_;
            ++dropped_;
            stalled_ = true;
            break;
        case SinkResult::Failed:
            ++failedFrames_;
            ++dropped_;
            break;
        case SinkResult::Cancelled: ++cancelled_; break;
        }
        {
            std::lock_guard<std::mutex> lock(diagLock_);
            if (diagSegmentOpen_) {
                switch (result) {
                case SinkResult::Delivered: ++diagCurrent_.framesOut; break;
                case SinkResult::Rejected: ++diagCurrent_.rejected; break;
                case SinkResult::Failed: ++diagCurrent_.failed; break;
                case SinkResult::Cancelled: ++diagCurrent_.cancelled; break;
                }
            }
        }
        if (result == SinkResult::Rejected) {
            diagAdd(diagReject, 0, 0);
            diagAnomaly(diagReject);
        } else if (result == SinkResult::Failed) {
            diagAdd(diagFailure, 0, 0);
            diagAnomaly(diagFailure);
        } else if (result == SinkResult::Cancelled) {
            diagAdd(diagCancel, 0, 0);
        }
#ifdef PF_RENDERER_MODE
        updateOsd();
#endif
    }
    bool enabled() const { return enabled_; }
    bool innerInGraph() const {
#ifdef PF_RENDERER_MODE
        return innerInGraph_;
#else
        return false;
#endif
    }

    InputPin *input() const { return input_; }
    OutputPin *output() const { return output_; }
    unsigned traceId() const { return traceId_; }
    // A renderer exposes its input pin only; the output pin feeds MPC-VR and is
    // deliberately invisible to the player's graph builder.
    int pinCount() const {
#ifdef PF_RENDERER_MODE
        return 1;
#else
        return 2;
#endif
    }
    IPin *pinAt(int index) const {
        if (index == 0)
            return input_;
#ifndef PF_RENDERER_MODE
        if (index == 1)
            return output_;
#endif
        return nullptr;
    }
    const AM_MEDIA_TYPE *advertised() const {
        const AM_MEDIA_TYPE *type = output_ ? output_->mediaType() : nullptr;
        return type ? type : (input_ ? input_->mediaType() : nullptr);
    }
    const AM_MEDIA_TYPE *accepted() const { return accepted_; }

  private:
    REFERENCE_TIME duration() const {
        // Round instead of truncating: 60 fps needs 166667 ticks, and the
        // truncated value left a one-tick gap at the end of every frame.
        return REFERENCE_TIME((10000000LL * target_.den + target_.num / 2) / target_.num);
    }

    std::atomic<ULONG> refs_{1};
    FILTER_STATE state_ = State_Stopped;
    IFilterGraph *graph_ = nullptr;
    IReferenceClock *clock_ = nullptr;
    InputPin *input_ = nullptr;
    OutputPin *output_ = nullptr;
    CpuMatcher cpu_;
    std::unique_ptr<Matcher> matcher_;
    std::wstring backend_ = L"cpu";
    Format format_;
    Frame packed_;
    REFERENCE_TIME baseTime_ = 0;
    bool baseKnown_ = false;
    long long segmentIndex_ = 0;
    long long lastValidIndex_ = -1;
    REFERENCE_TIME lastPts_ = 0;
    bool lastPtsKnown_ = false;
    std::vector<std::pair<REFERENCE_TIME, Frame>> pending_;
    bool firstOutput_ = true;
    bool gapPending_ = false;
    int vfrStrikes_ = 0;
    bool passthroughSegment_ = false;
    bool baseDegraded_ = false;
    bool tenBitLogged_ = false;
    AM_MEDIA_TYPE *accepted_ = nullptr;
    bool autoWireTried_ = false;
    std::atomic<bool> wireWatchStarted_{false};
#ifdef PF_RENDERER_MODE
    IBaseFilter *inner_ = nullptr;
    IPin *innerIn_ = nullptr;
    bool wiring_ = false;
    HMODULE innerModule_ = nullptr;
    bool innerInGraph_ = false;
    REFERENCE_TIME clockBase_ = 0;
    REFERENCE_TIME mediaBase_ = 0;
    bool hasBase_ = false;
    pfvr::Presentation presentation_;
    std::atomic<bool> pacing_{false};
    IBasicVideo *innerBasic_ = nullptr;
    IVideoWindow *innerWindow_ = nullptr;
    int destWidth_ = 0;
    int destHeight_ = 0;
    std::unique_ptr<pfvr::OsdThread> osd_;
    bool osdEnabled_ = false;
    wchar_t osdHotkey_[16] = L"F2";
    std::atomic<std::int64_t> osdLastMs_{0};
    HWND osdOwner_ = nullptr;
    RECT osdDest_{};
    bool osdShown_ = false;
#endif
    Rate source_{24, 1}, target_{60, 1};
    int radius_ = 6;
    bool radiusLogged_ = false;
    std::unique_ptr<frc::Pipeline> pipeline_;
    bool logged_ = false;
    std::atomic<bool> flushing_{false};
    std::atomic<std::uint64_t> generation_{0};
    std::atomic<bool> stalled_{false};
    std::mutex pipelineLock_;
    HANDLE wake_ = nullptr;
    std::atomic<std::uint64_t> rejected_{0}, failedFrames_{0}, cancelled_{0};
    std::atomic<std::int64_t> lateLastUs_{0}, lateMaxUs_{0};
    std::atomic<std::uint64_t> lateSamples_{0};
    std::atomic<bool> enabled_{false};
    std::atomic<std::uint64_t> framesIn_{0}, framesOut_{0}, dropped_{0};
    unsigned traceId_ = 0;
    long long sampleIndex_ = 0;
    std::uint64_t diagNowMs() const;
    void diagAdd(std::uint32_t type, std::int64_t a = 0, std::int64_t b = 0);
    void diagAnomaly(std::uint32_t reason);
    void diagFinalizeLocked(std::uint64_t now);
    void diagBeginSegmentLocked();
    void diagCloseSegmentLocked(std::uint32_t flags);
    static std::wstring diagSegmentJson(const pfvr::FrcSegmentV1 &segment);
    static std::wstring diagRecordJson(const DiagRecord &record);
    mutable std::mutex diagLock_;
    static constexpr std::size_t diagRingCapacity = 4096;
    DiagEvent diagRing_[diagRingCapacity];
    std::uint32_t diagHead_ = 0, diagCount_ = 0;
    std::vector<pfvr::FrcSegmentV1> diagSegments_;
    pfvr::FrcSegmentV1 diagCurrent_{};
    bool diagSegmentOpen_ = false;
    std::vector<DiagRecord> diagRecords_;
    bool diagCapture_ = false;
    std::uint64_t diagCaptureStart_ = 0, diagCaptureEnd_ = 0;
    std::uint32_t diagCaptureReason_ = 0;
    std::size_t diagCaptureIndex_ = 0;
    pfvr::FrcSegmentV1 diagCaptureSegment_{};
    std::vector<DiagEvent> diagCaptureEvents_;
    struct PerfRing {
        std::int64_t samples[128]{};
        std::uint32_t count = 0, head = 0;
    };
    PerfRing perfRings_[pfvr::frcPerfStageCount];
    std::mutex perfLock_;
    std::int64_t perfNowUs() const;
    void perfAdd(std::uint32_t stage, std::int64_t us);
    polaris::PairStats algoStats_{};
    bool algoValid_ = false;
    std::mutex controlLock_;
    pfvr::FrcConfigV1 controlActive_{};
    std::uint32_t controlRevision_ = 1;
    std::uint32_t controlSource_ = pfvr::frcSourceDefault;
    std::map<std::uint32_t, pfvr::FrcConfigV1> previews_;
    std::uint32_t nextPreviewId_ = 1;
    std::uint64_t instanceId_ = 0;
    static inline std::atomic<std::uint64_t> instanceCounter_{1};
    void validateConfigLocked(const pfvr::FrcConfigV1 &config,
                              pfvr::FrcValidationV1 &result);
    bool rebuildPipelineLocked(const pfvr::FrcConfigV1 &config);
    void publishInstance();
    void startChannel();
    pfvr::ChannelServer channel_;
    void noteSynthesisFailure(const wchar_t *reason);
    std::mutex healthLock_;
    std::wstring failureReason_;
    std::atomic<std::uint32_t> synthesisFailures_{0};
    std::atomic<std::uint64_t> lastFailureQpcMs_{0};
    std::atomic<bool> deviceFallback_{false};
    bool injectSynthesisFailure_ = false;
    std::uint64_t milestone_ = 120;
};

// ---------------------------------------------------------------- pins

void PinBase::attach(IPin *peer, const AM_MEDIA_TYPE *type) {
    freeType();
    peer_ = peer;
    if (peer_)
        peer_->AddRef();
    if (type) {
        type_ = static_cast<AM_MEDIA_TYPE *>(CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
        if (type_) {
            *type_ = *type;
            type_->pbFormat = nullptr;
            type_->cbFormat = 0;
            if (type->pbFormat && type->cbFormat) {
                type_->pbFormat = static_cast<BYTE *>(CoTaskMemAlloc(type->cbFormat));
                if (type_->pbFormat) {
                    std::memcpy(type_->pbFormat, type->pbFormat, type->cbFormat);
                    type_->cbFormat = type->cbFormat;
                }
            }
        }
    }
}

void PinBase::freeType() {
    if (!type_)
        return;
    if (type_->pbFormat)
        CoTaskMemFree(type_->pbFormat);
    CoTaskMemFree(type_);
    type_ = nullptr;
}

HRESULT PinBase::QueryInterface(REFIID iid, void **out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (iid != IID_IUnknown && iid != IID_IPin)
        return E_NOINTERFACE;
    *out = this;
    AddRef();
    return S_OK;
}

HRESULT PinBase::Connect(IPin *other, const AM_MEDIA_TYPE *type) {
    return dir_ == PINDIR_INPUT ? connectUpstream(other, type) : connectDownstream(other, type);
}

HRESULT PinBase::ReceiveConnection(IPin *other, const AM_MEDIA_TYPE *type) {
    if (!other || !type)
        return E_POINTER;
    if (peer_)
        return VFW_E_ALREADY_CONNECTED;
    const HRESULT hr = owner_->configure(type);
    if (FAILED(hr)) {
        noteRejectedType(type);
        return hr;
    }
    attach(other, type);
    noteEvent(L"connect: input accepted");
    return S_OK;
}

HRESULT PinBase::Disconnect() {
    if (!peer_)
        return S_FALSE;
    IPin *peer = peer_;
    peer_ = nullptr;
    peer->Release();
    freeType();
    return S_OK;
}

HRESULT PinBase::ConnectedTo(IPin **pin) {
    if (!pin)
        return E_POINTER;
    if (!peer_)
        return VFW_E_NOT_CONNECTED;
    *pin = peer_;
    peer_->AddRef();
    return S_OK;
}

HRESULT PinBase::ConnectionMediaType(AM_MEDIA_TYPE *type) {
    if (!type)
        return E_POINTER;
    if (!type_)
        return VFW_E_NOT_CONNECTED;
    *type = *type_;
    type->pbFormat = nullptr;
    type->cbFormat = 0;
    if (type_->pbFormat && type_->cbFormat) {
        type->pbFormat = static_cast<BYTE *>(CoTaskMemAlloc(type_->cbFormat));
        if (!type->pbFormat)
            return E_OUTOFMEMORY;
        std::memcpy(type->pbFormat, type_->pbFormat, type_->cbFormat);
        type->cbFormat = type_->cbFormat;
    }
    return S_OK;
}

HRESULT PinBase::QueryPinInfo(PIN_INFO *info) {
    if (!info)
        return E_POINTER;
    info->pFilter = static_cast<IBaseFilter *>(owner_);
    owner_->AddRef();
    info->dir = dir_;
    StringCchCopyW(info->achName, 128, name_);
    return S_OK;
}

HRESULT PinBase::QueryDirection(PIN_DIRECTION *dir) {
    if (!dir)
        return E_POINTER;
    *dir = dir_;
    return S_OK;
}

HRESULT PinBase::QueryId(LPWSTR *id) {
    if (!id)
        return E_POINTER;
    const auto size = (wcslen(name_) + 1) * sizeof(wchar_t);
    auto *text = static_cast<wchar_t *>(CoTaskMemAlloc(size));
    if (!text)
        return E_OUTOFMEMORY;
    std::memcpy(text, name_, size);
    *id = text;
    return S_OK;
}

HRESULT PinBase::EnumMediaTypes(IEnumMediaTypes **out) {
    noteEvent(L"query: EnumMediaTypes");
    if (!out)
        return E_POINTER;
    *out = nullptr;
    const AM_MEDIA_TYPE *type = owner_->advertised();
    if (!type) {
        *out = new (std::nothrow) EmptyTypes;
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    *out = new (std::nothrow) OneType(type);
    return *out ? S_OK : E_OUTOFMEMORY;
}

HRESULT PinBase::BeginFlush() {
    owner_->onFlush(true);
    return S_OK;
}

HRESULT PinBase::EndFlush() {
    owner_->onFlush(false);
    return S_OK;
}

HRESULT PinBase::NewSegment(REFERENCE_TIME start, REFERENCE_TIME stop, double rate) {
    owner_->onNewSegment(start, stop, rate);
    return S_OK;
}

HRESULT InputPin::QueryInterface(REFIID iid, void **out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (iid == IID_IMemInputPin) {
        *out = static_cast<IMemInputPin *>(this);
        AddRef();
        return S_OK;
    }
    return PinBase::QueryInterface(iid, out);
}

HRESULT InputPin::connectUpstream(IPin *other, const AM_MEDIA_TYPE *type) {
    if (!other || !type)
        return E_POINTER;
    if (peer())
        return VFW_E_ALREADY_CONNECTED;
    const HRESULT configured = owner()->configure(type);
    if (FAILED(configured)) {
        noteRejectedType(type);
        return configured;
    }
    const HRESULT hr = other->ReceiveConnection(this, type);
    if (FAILED(hr)) {
        noteConnect(L"upstream ReceiveConnection", hr);
        return hr;
    }
    attach(other, type);
    noteEvent(L"connect: upstream ok");
    return S_OK;
}

HRESULT InputPin::Receive(IMediaSample *sample) {
    if (!connected())
        return VFW_E_NOT_CONNECTED;
    return owner_->onSample(sample);
}

HRESULT InputPin::GetAllocator(IMemAllocator **out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (allocator_) {
        allocator_->AddRef();
        *out = allocator_;
        return S_OK;
    }
    const AM_MEDIA_TYPE *type = owner()->accepted();
    if (!type)
        return VFW_E_NOT_CONNECTED;
    Format format;
    Rate source;
    if (!parseFormat(type, format, source))
        return VFW_E_TYPE_NOT_ACCEPTED;
    IMemAllocator *allocator = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_MemoryAllocator, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IMemAllocator, reinterpret_cast<void **>(&allocator));
    if (FAILED(hr))
        return hr;
    ALLOCATOR_PROPERTIES props{2, long(format.buffer()), 1, 0};
    ALLOCATOR_PROPERTIES actual{};
    hr = allocator->SetProperties(&props, &actual);
    if (SUCCEEDED(hr))
        hr = allocator->Commit();
    if (FAILED(hr)) {
        allocator->Release();
        return hr;
    }
    allocator_ = allocator;
    allocator_->AddRef();
    *out = allocator;
    return S_OK;
}

HRESULT InputPin::EndOfStream() {
    return owner_->onEndOfStream();
}

HRESULT OutputPin::ConnectionMediaType(AM_MEDIA_TYPE *type) {
    const HRESULT connected = PinBase::ConnectionMediaType(type);
    if (SUCCEEDED(connected))
        return connected;
    const AM_MEDIA_TYPE *advertised = owner()->advertised();
    if (!advertised || !type)
        return connected;
    *type = *advertised;
    type->pbFormat = nullptr;
    type->cbFormat = 0;
    if (advertised->pbFormat && advertised->cbFormat) {
        type->pbFormat = static_cast<BYTE *>(CoTaskMemAlloc(advertised->cbFormat));
        if (!type->pbFormat)
            return E_OUTOFMEMORY;
        std::memcpy(type->pbFormat, advertised->pbFormat, advertised->cbFormat);
        type->cbFormat = advertised->cbFormat;
    }
    noteEvent(L"query: ConnectionMediaType served the negotiated type");
    return S_OK;
}

HRESULT OutputPin::connectDownstream(IPin *other, const AM_MEDIA_TYPE *type) {
    std::fprintf(stderr, "trace: connectDownstream\n");
    std::fflush(stderr);
    if (!other || !type)
        return E_POINTER;
    if (peer())
        return VFW_E_ALREADY_CONNECTED;
    Format format;
    Rate source;
    if (!parseFormat(type, format, source)) {
        noteRejectedType(type);
        return VFW_E_TYPE_NOT_ACCEPTED;
    }
    HRESULT hr = other->ReceiveConnection(this, type);
    if (FAILED(hr)) {
        noteConnect(L"downstream ReceiveConnection", hr);
        return hr;
    }
    IMemInputPin *sink = nullptr;
    hr = other->QueryInterface(IID_IMemInputPin, reinterpret_cast<void **>(&sink));
    if (FAILED(hr)) {
        noteConnect(L"downstream IMemInputPin", hr);
        other->Disconnect();
        return hr;
    }
    IMemAllocator *allocator = nullptr;
    hr = sink->GetAllocator(&allocator);
    if (FAILED(hr) || !allocator)
        noteConnect(L"downstream GetAllocator", FAILED(hr) ? hr : E_FAIL);
    ALLOCATOR_PROPERTIES props{2, long(format.buffer()), 1, 0};
    ALLOCATOR_PROPERTIES actual{};
    if (SUCCEEDED(hr) && allocator) {
        hr = allocator->SetProperties(&props, &actual);
        if (SUCCEEDED(hr) && actual.cbBuffer < props.cbBuffer) {
            noteConnect(L"downstream allocator size", E_OUTOFMEMORY);
            hr = E_OUTOFMEMORY;
        }
        if (SUCCEEDED(hr)) {
            hr = allocator->Commit();
            if (FAILED(hr))
                noteConnect(L"downstream allocator commit", hr);
        } else if (FAILED(hr)) {
            noteConnect(L"downstream SetProperties", hr);
        }
        if (SUCCEEDED(hr)) {
            const HRESULT notified = sink->NotifyAllocator(allocator, FALSE);
            wchar_t line[160]{};
            StringCchPrintfW(line, 160, L"connect: NotifyAllocator hr=0x%08lX",
                             static_cast<unsigned long>(notified));
            noteEvent(line);
        }
    }
    if (FAILED(hr)) {
        if (allocator)
            allocator->Release();
        sink->Release();
        other->Disconnect();
        return hr;
    }
    allocator_ = allocator;
    sink_ = sink;
    setGeometry(format.size.width, format.size.height, format.stride);
    attach(other, type);
    owner()->configure(type);
    {
        wchar_t line[160]{};
        StringCchPrintfW(line, 160, L"connect: downstream ok stride=%d buffer=%d", format.stride,
                         format.buffer());
        noteEvent(line);
    }
    return S_OK;
}

HRESULT OutputPin::Disconnect() {
    endStream();
    return PinBase::Disconnect();
}

void OutputPin::beginStream() {
    if (allocator_)
        allocator_->Commit();
}

void OutputPin::endStream() {
    if (allocator_) {
        allocator_->Decommit();
        allocator_->Release();
        allocator_ = nullptr;
    }
    if (sink_) {
        sink_->Release();
        sink_ = nullptr;
    }
}

SinkResult OutputPin::deliver(View bytes, REFERENCE_TIME start, REFERENCE_TIME end,
                              std::uint64_t gen, bool preroll, bool discontinuity) {
    if (owner()->cancelled(gen))
        return SinkResult::Cancelled;
#ifdef PF_RENDERER_MODE
    if (!owner()->innerInGraph())
        owner()->pace(start, gen);
    {
        static std::atomic<int> sampled{0};
        if (sampled.fetch_add(1) == 0 && bytes.size() > 1024) {
            double sum = 0;
            for (int i = 0; i < 1000; ++i)
                sum += bytes.data()[std::size_t(i) * (bytes.size() / 1000)];
            wchar_t line[128]{};
            StringCchPrintfW(line, 128, L"renderer: first frame mean=%.1f", sum / 1000.0);
            noteEvent(line);
        }
    }
#endif
    if (owner()->cancelled(gen))
        return SinkResult::Cancelled;
    trace().add(traceDeliver, owner()->traceId(), start, end);
    if (!allocator_ || !sink_)
        return SinkResult::Failed;
    IMediaSample *sample = nullptr;
    HRESULT hr = allocator_->GetBuffer(&sample, nullptr, nullptr, 0);
    if (FAILED(hr)) {
        if (!deliveryLogged_) {
            noteConnect(L"GetBuffer", hr);
            deliveryLogged_ = true;
        }
        return SinkResult::Failed;
    }
    BYTE *target = nullptr;
    if (SUCCEEDED(sample->GetPointer(&target)) && target && width_ > 0) {
        if (stride_ == width_) {
            std::memcpy(target, bytes.data(), bytes.size());
        } else {
            // The decoder pads rows; the pipeline works on packed frames.
            const BYTE *source = bytes.data();
            for (int y = 0; y < height_; ++y)
                std::memcpy(target + std::size_t(y) * stride_,
                            source + std::size_t(y) * width_, width_);
            const BYTE *sourceUV = source + std::size_t(width_) * height_;
            BYTE *targetUV = target + std::size_t(stride_) * height_;
            for (int y = 0; y < height_ / 2; ++y)
                std::memcpy(targetUV + std::size_t(y) * stride_,
                            sourceUV + std::size_t(y) * width_, width_);
        }
    }
    else {
        hr = E_FAIL;
    }
    if (SUCCEEDED(hr)) {
        sample->SetActualDataLength(long(std::size_t(stride_) * height_ * 3 / 2));
        sample->SetTime(&start, &end);
        sample->SetSyncPoint(TRUE);
        sample->SetPreroll(preroll ? TRUE : FALSE);
        sample->SetDiscontinuity(discontinuity ? TRUE : FALSE);
#ifdef PF_RENDERER_MODE
        sample->SetMediaType(const_cast<AM_MEDIA_TYPE *>(owner()->accepted()));
#endif
        LARGE_INTEGER before{}, after{}, frequency{};
        QueryPerformanceCounter(&before);
        hr = sink_->Receive(sample);
        QueryPerformanceCounter(&after);
        QueryPerformanceFrequency(&frequency);
        const long long micros =
            frequency.QuadPart ? (after.QuadPart - before.QuadPart) * 1000000 / frequency.QuadPart
                               : 0;
        trace().add(traceReceive, owner()->traceId(), hr, micros, start);
        if (trace().enabled()) {
            const long long qpcMs =
                frequency.QuadPart ? before.QuadPart * 1000 / frequency.QuadPart : 0;
            trace().add(tracePresent, owner()->traceId(), qpcMs, lumaMean(bytes), start);
        }
        if (FAILED(hr) && !deliveryLogged_) {
            noteConnect(L"downstream Receive", hr);
            deliveryLogged_ = true;
        }
    }
    sample->Release();
    if (hr == S_OK)
        return SinkResult::Delivered;
    if (hr == S_FALSE)
        return SinkResult::Rejected;
    return SinkResult::Failed;
}

SinkResult OutputPin::forward(IMediaSample *sample, std::uint64_t gen) {
    if (owner()->cancelled(gen))
        return SinkResult::Cancelled;
    if (!sink_)
        return SinkResult::Failed;
#ifdef PF_RENDERER_MODE
    if (!owner()->innerInGraph()) {
        REFERENCE_TIME start = 0, stop = 0;
        if (SUCCEEDED(sample->GetTime(&start, &stop)))
            owner()->pace(start, gen);
    }
#endif
    // A flush may have happened while pace() waited; do not hand an old
    // generation's sample to the downstream sink after it resumes.
    if (owner()->cancelled(gen))
        return SinkResult::Cancelled;
    sample->AddRef();
    LARGE_INTEGER before{}, after{}, frequency{};
    QueryPerformanceCounter(&before);
    const HRESULT hr = sink_->Receive(sample);
    QueryPerformanceCounter(&after);
    QueryPerformanceFrequency(&frequency);
    const long long micros =
        frequency.QuadPart ? (after.QuadPart - before.QuadPart) * 1000000 / frequency.QuadPart : 0;
    trace().add(traceReceive, owner()->traceId(), hr, micros);
    if (trace().enabled()) {
        BYTE *data = nullptr;
        long length = 0;
        if (SUCCEEDED(sample->GetPointer(&data)) && data)
            length = sample->GetActualDataLength();
        const long long qpcMs =
            frequency.QuadPart ? before.QuadPart * 1000 / frequency.QuadPart : 0;
        REFERENCE_TIME presentStart = 0, presentStop = 0;
        if (FAILED(sample->GetTime(&presentStart, &presentStop)))
            presentStart = 0;
        trace().add(tracePresent, owner()->traceId(), qpcMs, lumaMean(View(data, std::size_t(length))),
                    presentStart);
    }
    sample->Release();
    if (hr == S_OK)
        return SinkResult::Delivered;
    if (hr == S_FALSE)
        return SinkResult::Rejected;
    return SinkResult::Failed;
}

// ---------------------------------------------------------------- filter

Filter::Filter() {
    ++live;
    traceId_ = trace().nextInstance();
    wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    SavedConfig saved{};
    const bool savedOk = loadSavedConfig(saved);
    const char *envEnabled = std::getenv("POLARISFLOW_FRC");
    const char *envGpu = std::getenv("POLARISFLOW_FRC_GPU");
    const bool enabled = envEnabled ? (envEnabled[0] == '1')
                                    : (savedOk ? saved.enabled != 0 : false);
    bool wantGpu = envGpu ? (envGpu[0] != '0') : (savedOk ? saved.gpu != 0 : true);
    int radius = savedOk ? static_cast<int>(saved.radius) : 6;
    if (const char *envRadius = std::getenv("POLARISFLOW_FRC_RADIUS")) {
        const int value = std::atoi(envRadius);
        if (value >= 1 && value <= 16)
            radius = value;
    }
    enabled_ = enabled;
    radius_ = radius;
    matcher_ = std::make_unique<CpuMatcher>();
#ifdef PF_VULKAN
    if (wantGpu) {
        try {
            matcher_ = make_vulkan();
            backend_ = L"vulkan";
        } catch (const std::exception &error) {
            backend_ = L"cpu (" + widen(error.what()) + L")";
        }
    }
#else
    if (wantGpu)
        backend_ = L"cpu (no PF_VULKAN)";
#endif
    instanceId_ = instanceCounter_++;
    controlActive_ = {};
    controlActive_.instanceId = instanceId_;
    controlActive_.enabled = enabled ? 1 : 0;
    controlActive_.radius = static_cast<std::uint32_t>(radius);
    controlActive_.mode = 0;
    controlActive_.gpu = wantGpu ? 1 : 0;
    controlRevision_ = savedOk ? saved.revision : 1;
    controlActive_.expectedRevision = controlRevision_;
    controlSource_ = (envEnabled || envGpu) ? pfvr::frcSourceEnvironment
                     : savedOk           ? pfvr::frcSourceSaved
                                         : pfvr::frcSourceDefault;
    injectSynthesisFailure_ = std::getenv("POLARISFLOW_FRC_TEST_SYNTH_FAIL") != nullptr;
    publishInstance();
    startChannel();
    input_ = new (std::nothrow) InputPin(this);
    output_ = new (std::nothrow) OutputPin(this);
    if (!input_ || !output_)
        throw std::bad_alloc();
}

Filter::~Filter() {
    channel_.stop();
    pfvr::removeInstance(GetCurrentProcessId(), instanceId_);
#ifdef PF_RENDERER_MODE
    if (osd_) {
        osd_->stop();
        osd_.reset();
    }
#endif
    if (wake_)
        CloseHandle(wake_);
    pipeline_.reset();
    freeType(accepted_);
#ifdef PF_RENDERER_MODE
    if (innerIn_)
        innerIn_->Release();
    if (innerBasic_)
        innerBasic_->Release();
    if (innerWindow_)
        innerWindow_->Release();
    if (inner_)
        inner_->Release();
    if (innerModule_)
        FreeLibrary(innerModule_);
#endif
    input_->Release();
    output_->Release();
    if (clock_)
        clock_->Release();
    if (graph_)
        graph_->Release();
    --live;
}

class Pages final : public ISpecifyPropertyPages {
    std::atomic<ULONG> refs_{1};
    ~Pages() = default;

  public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_ISpecifyPropertyPages)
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
    HRESULT STDMETHODCALLTYPE GetPages(CAUUID *out) override {
        if (!out)
            return E_POINTER;
        out->pElems = static_cast<GUID *>(CoTaskMemAlloc(sizeof(GUID)));
        if (!out->pElems)
            return E_OUTOFMEMORY;
        out->pElems[0] = pfvr::frcPageId;
        out->cElems = 1;
        return S_OK;
    }
};

class Status final : public pfvr::IFrcStatus {
    std::atomic<ULONG> refs_{1};
    Filter *owner_;
    ~Status() { owner_->Release(); }

  public:
    explicit Status(Filter *owner) : owner_(owner) { owner_->AddRef(); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != pfvr::frcStatusId)
            return E_NOINTERFACE;
        *out = static_cast<pfvr::IFrcStatus *>(this);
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
    HRESULT STDMETHODCALLTYPE Read(pfvr::FrcCounters *out) override {
        if (!out)
            return E_POINTER;
        *out = {};
        owner_->counters(*out);
        return S_OK;
    }
};

// Read-only page: backend, rates and counters. Reopen it to refresh.
class Page final : public IPropertyPage {
    std::atomic<ULONG> refs_{1};
    IUnknown *owner_ = nullptr;
    IPropertyPageSite *site_ = nullptr;
    HWND window_ = nullptr;
    HWND overview_ = nullptr;
    HWND enabledBox_ = nullptr;
    HWND radiusLabel_ = nullptr;
    HWND radiusBox_ = nullptr;
    HWND lockEnabled_ = nullptr;
    HWND lockRadius_ = nullptr;
    HWND gpuLabel_ = nullptr;
    HWND gpuBox_ = nullptr;
    HWND lockGpu_ = nullptr;
    HWND statusText_ = nullptr;
    HWND tabButtons_[6]{};
    int activeTab_ = 0;
    HWND diagSummary_ = nullptr;
    HWND diagJson_ = nullptr;
    HWND diagCsv_ = nullptr;
    HWND enhanceNote_ = nullptr;
    HWND osdNote_ = nullptr;
    HWND presetNote_ = nullptr;
    pfvr::PageDraft *draft_ = nullptr;
    static LRESULT CALLBACK panelProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    void syncControls();
    void refreshPanel();
    void applyDraft();
    void showTab(int index);
    void exportDiagnostics(bool csv);
    ~Page() {
        Deactivate();
        SetObjects(0, nullptr);
        SetPageSite(nullptr);
    }

  public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IPropertyPage)
            return E_NOINTERFACE;
        *out = static_cast<IPropertyPage *>(this);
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
    HRESULT STDMETHODCALLTYPE SetPageSite(IPropertyPageSite *next) override {
        if (next)
            next->AddRef();
        if (site_)
            site_->Release();
        site_ = next;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetObjects(ULONG count, IUnknown **targets) override {
        if (count > 1 || (count && !targets))
            return E_INVALIDARG;
        IUnknown *next = count ? targets[0] : nullptr;
        if (next)
            next->AddRef();
        if (owner_)
            owner_->Release();
        owner_ = next;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPageInfo(PROPPAGEINFO *info) override {
        if (!info)
            return E_POINTER;
        *info = {};
        info->cb = sizeof(*info);
        info->size = {520, 340};
        const wchar_t title[] = L"PolarisFlow FRC";
        info->pszTitle = static_cast<wchar_t *>(CoTaskMemAlloc(sizeof(title)));
        if (!info->pszTitle)
            return E_OUTOFMEMORY;
        std::memcpy(info->pszTitle, title, sizeof(title));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Activate(HWND parent, LPCRECT rect, BOOL) override {
        if (!parent || !rect)
            return E_INVALIDARG;
        if (window_)
            return E_UNEXPECTED;
        static bool registered = false;
        if (!registered) {
            WNDCLASSEXW cls{};
            cls.cbSize = sizeof(cls);
            cls.lpfnWndProc = panelProc;
            cls.hInstance = GetModuleHandleW(nullptr);
            cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
            cls.lpszClassName = L"PolarisFlowPage";
            if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
                return E_FAIL;
            registered = true;
        }
        const int width = rect->right - rect->left;
        const int height = rect->bottom - rect->top;
        window_ = CreateWindowExW(0, L"PolarisFlowPage", L"", WS_CHILD | WS_VISIBLE, rect->left,
                                  rect->top, width, height, parent, nullptr,
                                  GetModuleHandleW(nullptr), this);
        if (!window_)
            return E_FAIL;
        pfvr::IFrcControl *control = nullptr;
        if (owner_ &&
            SUCCEEDED(owner_->QueryInterface(pfvr::frcControlId,
                                             reinterpret_cast<void **>(&control))) &&
            control) {
            draft_ = new (std::nothrow) pfvr::PageDraft();
            if (draft_)
                draft_->Load(control);
            control->Release();
        }
        const DWORD base = WS_CHILD | WS_VISIBLE;
        const wchar_t *tabTitles[6] = {L"Overview", L"Interpolation", L"Diagnostics",
                                       L"Enhance",  L"OSD",           L"Presets"};
        for (int tab = 0; tab < 6; ++tab) {
            tabButtons_[tab] = CreateWindowExW(
                0, L"BUTTON", tabTitles[tab], base | BS_PUSHBUTTON, 8 + tab * 82, 6, 80, 24,
                window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(4000 + tab)), nullptr,
                nullptr);
            SendMessageW(tabButtons_[tab], WM_SETFONT,
                         reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        }
        overview_ = CreateWindowExW(0, L"STATIC", L"", base | SS_LEFT | SS_NOPREFIX, 8, 42,
                                    width - 16, 150, window_, nullptr, nullptr, nullptr);
        enabledBox_ = CreateWindowExW(
            0, L"BUTTON", L"Interpolation", base | BS_AUTOCHECKBOX, 8, 52, 150, 22, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(1001)), nullptr, nullptr);
        radiusLabel_ = CreateWindowExW(0, L"STATIC", L"Radius:", base, 170, 54, 50, 20,
                                       window_, nullptr, nullptr, nullptr);
        radiusBox_ = CreateWindowExW(
            0, L"COMBOBOX", L"", base | CBS_DROPDOWNLIST, 222, 52, 60, 140, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(1002)), nullptr, nullptr);
        for (int value = 1; value <= 8; ++value) {
            wchar_t item[8]{};
            swprintf_s(item, L"%d", value);
            SendMessageW(radiusBox_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item));
        }
        lockRadius_ = CreateWindowExW(
            0, L"BUTTON", L"Lock radius", base | BS_AUTOCHECKBOX, 300, 52, 110, 22, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(1004)), nullptr, nullptr);
        lockEnabled_ = CreateWindowExW(
            0, L"BUTTON", L"Lock interpolation", base | BS_AUTOCHECKBOX, 8, 80, 150, 22, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(1003)), nullptr, nullptr);
        gpuLabel_ = CreateWindowExW(0, L"STATIC", L"Backend:", base, 8, 112, 70, 20, window_,
                                    nullptr, nullptr, nullptr);
        gpuBox_ = CreateWindowExW(
            0, L"COMBOBOX", L"", base | CBS_DROPDOWNLIST, 80, 108, 80, 100, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(1005)), nullptr, nullptr);
        SendMessageW(gpuBox_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"CPU"));
        SendMessageW(gpuBox_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"GPU"));
        lockGpu_ = CreateWindowExW(
            0, L"BUTTON", L"Lock backend", base | BS_AUTOCHECKBOX, 176, 108, 120, 22, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(1006)), nullptr, nullptr);
        CreateWindowExW(0, L"BUTTON", L"Apply", base | BS_PUSHBUTTON, 8, 214, 80, 26, window_,
                        reinterpret_cast<HMENU>(static_cast<INT_PTR>(2001)), nullptr, nullptr);
        CreateWindowExW(0, L"BUTTON", L"Cancel", base | BS_PUSHBUTTON, 96, 214, 80, 26, window_,
                        reinterpret_cast<HMENU>(static_cast<INT_PTR>(2002)), nullptr, nullptr);
        CreateWindowExW(0, L"BUTTON", L"Defaults", base | BS_PUSHBUTTON, 184, 214, 90, 26,
                        window_,
                        reinterpret_cast<HMENU>(static_cast<INT_PTR>(2003)), nullptr, nullptr);
        statusText_ = CreateWindowExW(0, L"STATIC", L"", base | SS_LEFT | SS_NOPREFIX, 8, 250,
                                      width - 16, 60, window_, nullptr, nullptr, nullptr);
        diagSummary_ = CreateWindowExW(0, L"STATIC", L"", base | SS_LEFT | SS_NOPREFIX, 8, 42,
                                       width - 16, 146, window_, nullptr, nullptr, nullptr);
        diagJson_ = CreateWindowExW(
            0, L"BUTTON", L"Export JSON", base | BS_PUSHBUTTON, 8, 194, 100, 24, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(3001)), nullptr, nullptr);
        diagCsv_ = CreateWindowExW(
            0, L"BUTTON", L"Export CSV", base | BS_PUSHBUTTON, 116, 194, 100, 24, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(3002)), nullptr, nullptr);
        enhanceNote_ = CreateWindowExW(
            0, L"STATIC",
            L"Enhancement controls arrive with M7 (CfL / 4K / RAVU).\r\n"
            L"No enhancement parameter is exposed yet; this tab stays read-only.",
            base | SS_LEFT | SS_NOPREFIX, 8, 42, width - 16, 146, window_, nullptr, nullptr,
            nullptr);
        osdNote_ = CreateWindowExW(
            0, L"STATIC",
            L"OSD is controlled by the environment and hotkey:\r\n"
            L"  POLARISFLOW_OSD=1 enables the overlay\r\n"
            L"  POLARISFLOW_OSD_HOTKEY=<virtual key> (default F2)\r\n"
            L"Diagnostics export never contains paths, titles or media data.",
            base | SS_LEFT | SS_NOPREFIX, 8, 42, width - 16, 146, window_, nullptr, nullptr,
            nullptr);
        presetNote_ = CreateWindowExW(
            0, L"STATIC",
            L"Presets move to CP-03 (standalone panel, import/export).\r\n"
            L"Saved values already persist across instances; source precedence is\r\n"
            L"environment > saved file > defaults.",
            base | SS_LEFT | SS_NOPREFIX, 8, 42, width - 16, 146, window_, nullptr, nullptr,
            nullptr);
        for (HWND controlWindow : {overview_, enabledBox_, radiusLabel_, radiusBox_, lockEnabled_,
                                   lockRadius_, gpuLabel_, gpuBox_, lockGpu_,
                                   statusText_, diagSummary_, enhanceNote_, osdNote_,
                                   presetNote_})
            SendMessageW(controlWindow, WM_SETFONT,
                         reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        for (HWND button : {GetDlgItem(window_, 2001), GetDlgItem(window_, 2002),
                            GetDlgItem(window_, 2003), diagJson_, diagCsv_})
            SendMessageW(button, WM_SETFONT,
                         reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        refreshPanel();
        showTab(0);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Deactivate() override {
        if (window_)
            DestroyWindow(window_);
        window_ = nullptr;
        delete draft_;
        draft_ = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Show(UINT command) override {
        if (!window_)
            return E_UNEXPECTED;
        ShowWindow(window_, command);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Move(LPCRECT rect) override {
        if (!rect || !window_)
            return E_POINTER;
        const int width = rect->right - rect->left;
        if (!MoveWindow(window_, rect->left, rect->top, width, rect->bottom - rect->top, TRUE))
            return E_FAIL;
        if (overview_)
            MoveWindow(overview_, 8, 8, width - 16, 120, TRUE);
        if (statusText_)
            MoveWindow(statusText_, 8, 226, width - 16, 70, TRUE);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE IsPageDirty() override { return S_FALSE; }
    HRESULT STDMETHODCALLTYPE Apply() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Help(LPCOLESTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TranslateAccelerator(MSG *) override { return S_FALSE; }
};

LRESULT CALLBACK Page::panelProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_CREATE) {
        auto *create = reinterpret_cast<CREATESTRUCTW *>(lparam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return 0;
    }
    auto *self = reinterpret_cast<Page *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self)
        return DefWindowProcW(hwnd, message, wparam, lparam);
    if (message == WM_COMMAND) {
        const int id = LOWORD(wparam);
        if (id >= 4000 && id < 4006) {
            self->showTab(id - 4000);
            return 0;
        }
        if (id == 3001) {
            self->exportDiagnostics(false);
            return 0;
        }
        if (id == 3002) {
            self->exportDiagnostics(true);
            return 0;
        }
        if (id == 1001 && self->draft_) {
            self->draft_->setEnabled(SendMessageW(self->enabledBox_, BM_GETCHECK, 0, 0) ==
                                     BST_CHECKED);
            self->refreshPanel();
            return 0;
        }
        if (id == 1002 && self->draft_ && HIWORD(wparam) == CBN_SELCHANGE) {
            const int index =
                static_cast<int>(SendMessageW(self->radiusBox_, CB_GETCURSEL, 0, 0));
            if (index >= 0)
                self->draft_->setRadius(static_cast<std::uint32_t>(index + 1));
            self->refreshPanel();
            return 0;
        }
        if (id == 1003 && self->draft_) {
            self->draft_->setLock(
                pfvr::PageDraft::lockEnabled,
                SendMessageW(self->lockEnabled_, BM_GETCHECK, 0, 0) == BST_CHECKED);
            self->refreshPanel();
            return 0;
        }
        if (id == 1004 && self->draft_) {
            self->draft_->setLock(
                pfvr::PageDraft::lockRadius,
                SendMessageW(self->lockRadius_, BM_GETCHECK, 0, 0) == BST_CHECKED);
            self->refreshPanel();
            return 0;
        }
        if (id == 1005 && self->draft_ && HIWORD(wparam) == CBN_SELCHANGE) {
            const int index = static_cast<int>(SendMessageW(self->gpuBox_, CB_GETCURSEL, 0, 0));
            if (index >= 0)
                self->draft_->setGpu(index == 1);
            self->refreshPanel();
            return 0;
        }
        if (id == 1006 && self->draft_) {
            self->draft_->setLock(pfvr::PageDraft::lockGpu,
                                  SendMessageW(self->lockGpu_, BM_GETCHECK, 0, 0) == BST_CHECKED);
            self->refreshPanel();
            return 0;
        }
        if (id == 2001) {
            self->applyDraft();
            return 0;
        }
        if (id == 2002) {
            if (self->draft_)
                self->draft_->Cancel();
            self->refreshPanel();
            return 0;
        }
        if (id == 2003) {
            if (self->draft_)
                self->draft_->Defaults();
            self->refreshPanel();
            return 0;
        }
    }
    if (message == WM_ERASEBKGND) {
        RECT client{};
        GetClientRect(hwnd, &client);
        FillRect(reinterpret_cast<HDC>(wparam), &client,
                 reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
        return 1;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

void Page::syncControls() {
    if (!draft_)
        return;
    SendMessageW(enabledBox_, BM_SETCHECK,
                 draft_->draft().enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(radiusBox_, CB_SETCURSEL, draft_->draft().radius - 1, 0);
    SendMessageW(gpuBox_, CB_SETCURSEL, draft_->draft().gpu ? 1 : 0, 0);
    SendMessageW(lockEnabled_, BM_SETCHECK,
                 draft_->locked(pfvr::PageDraft::lockEnabled) ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(lockRadius_, BM_SETCHECK,
                 draft_->locked(pfvr::PageDraft::lockRadius) ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(lockGpu_, BM_SETCHECK,
                 draft_->locked(pfvr::PageDraft::lockGpu) ? BST_CHECKED : BST_UNCHECKED, 0);
    EnableWindow(enabledBox_, !draft_->locked(pfvr::PageDraft::lockEnabled));
    EnableWindow(radiusBox_, !draft_->locked(pfvr::PageDraft::lockRadius));
    EnableWindow(gpuBox_, !draft_->locked(pfvr::PageDraft::lockGpu));
}

void Page::refreshPanel() {
    syncControls();
    if (!draft_) {
        SetWindowTextW(overview_, L"No IFrcControl interface on this filter.");
        return;
    }
    pfvr::FrcCounters counters{};
    pfvr::IFrcStatus *status = nullptr;
    if (owner_ &&
        SUCCEEDED(owner_->QueryInterface(pfvr::frcStatusId,
                                         reinterpret_cast<void **>(&status))) &&
        status) {
        status->Read(&counters);
        status->Release();
    }
    pfvr::FrcHealthV1 health{};
    health.size = 0;
    pfvr::FrcOsdStateV1 osdState{};
    osdState.size = 0;
    pfvr::IFrcControl *control = nullptr;
    if (owner_ &&
        SUCCEEDED(owner_->QueryInterface(pfvr::frcControlId,
                                         reinterpret_cast<void **>(&control))) &&
        control) {
        control->GetHealth(&health);
        control->GetOsdState(&osdState);
        control->Release();
    }
    const wchar_t *sources[] = {L"default", L"saved", L"environment", L"control"};
    const wchar_t *source =
        draft_->active().source < 4 ? sources[draft_->active().source] : L"unknown";
    wchar_t healthText[160]{};
    if (health.fallbackActive)
        swprintf_s(healthText, L"FALLBACK (%ls)", health.reason);
    else
        wcscpy_s(healthText, L"ok");
    wchar_t text[1600]{};
    swprintf_s(
        text,
        L"PolarisFlow FRC   revision %u   source %ls\r\n"
        L"Active: enabled=%ls radius=%u    Draft: enabled=%ls radius=%u%ls\r\n"
        L"Backend: %ls   Rate: %d/%d -> %d/%d fps\r\n"
        L"Frames in/out/dropped: %llu / %llu / %llu\r\n"
        L"Health: %ls\r\n\r\n"
        L"Apply commits enabled/radius at the next frame pair. GPU or mode changes\r\n"
        L"need a reconnect and are refused without changing the active config.",
        draft_->active().revision, source, draft_->active().config.enabled ? L"on" : L"off",
        draft_->active().config.radius, draft_->draft().enabled ? L"on" : L"off",
        draft_->draft().radius, draft_->dirty() ? L"   [modified]" : L"",
        draft_->capabilities().backend, counters.sourceNum, counters.sourceDen,
        counters.targetNum, counters.targetDen,
        static_cast<unsigned long long>(counters.framesIn),
        static_cast<unsigned long long>(counters.framesOut),
        static_cast<unsigned long long>(counters.dropped), healthText);
    SetWindowTextW(overview_, text);
    pfvr::IFrcDiag *diag = nullptr;
    if (owner_ &&
        SUCCEEDED(owner_->QueryInterface(pfvr::frcDiagId,
                                         reinterpret_cast<void **>(&diag))) &&
        diag) {
        std::uint32_t segments = 0, total = 0, records = 0;
        diag->GetTimeline(nullptr, 0, &segments, &total);
        diag->GetRecordCount(&records);
        diag->Release();
        wchar_t summary[320]{};
        swprintf_s(summary,
                   L"Segments: %u   Anomaly/mark records: %u\r\n\r\n"
                   L"Export writes a local JSON/CSV file. It never contains paths,\r\n"
                   L"titles or decoded media data.",
                   total, records);
        SetWindowTextW(diagSummary_, summary);
    }
    wchar_t osdText[420]{};
    swprintf_s(osdText,
               L"OSD overlay: %ls    visible: %ls\r\n"
               L"Hotkey: %ls\r\n\r\n"
               L"Runtime control is environment-only:\r\n"
               L"  POLARISFLOW_OSD=1 before launching the player\r\n"
               L"  POLARISFLOW_OSD_HOTKEY=<virtual key> (default F2)\r\n"
               L"The overlay never contains paths, titles or media data.",
               osdState.enabled ? L"enabled" : L"disabled",
               osdState.visible ? L"yes" : L"no", osdState.hotkey);
    SetWindowTextW(osdNote_, osdText);
    wchar_t statusLine[512]{};
    swprintf_s(statusLine, L"%ls%ls%ls", draft_->status(),
               draft_->validation().reason[0] ? L"  |  " : L"",
               draft_->validation().reason[0] ? draft_->validation().reason : L"");
    SetWindowTextW(statusText_, statusLine);
}

void Page::applyDraft() {
    if (!draft_)
        return;
    if (draft_->Validate() && draft_->validation().requiresReconnect) {
        const int answer = MessageBoxW(
            window_,
            L"This change needs the player to restart.\r\n"
            L"Save it for the next launch? The current playback keeps config A.",
            L"PolarisFlow", MB_YESNO | MB_ICONQUESTION);
        if (answer == IDYES)
            draft_->SaveDeferred();
        refreshPanel();
        return;
    }
    draft_->Apply();
    refreshPanel();
}

void Page::showTab(int index) {
    activeTab_ = index < 0 || index > 5 ? 0 : index;
    for (int i = 0; i < 6; ++i)
        if (tabButtons_[i])
            EnableWindow(tabButtons_[i], i != activeTab_);
    const auto show = [](HWND control, bool visible) {
        if (control)
            ShowWindow(control, visible ? SW_SHOW : SW_HIDE);
    };
    show(overview_, activeTab_ == 0);
    const bool interpolation = activeTab_ == 1;
    for (HWND control : {enabledBox_, radiusLabel_, radiusBox_, lockEnabled_, lockRadius_,
                         gpuLabel_, gpuBox_, lockGpu_})
        show(control, interpolation);
    show(diagSummary_, activeTab_ == 2);
    show(diagJson_, activeTab_ == 2);
    show(diagCsv_, activeTab_ == 2);
    show(enhanceNote_, activeTab_ == 3);
    show(osdNote_, activeTab_ == 4);
    show(presetNote_, activeTab_ == 5);
}

void Page::exportDiagnostics(bool csv) {
    pfvr::IFrcDiag *diag = nullptr;
    if (!owner_ ||
        FAILED(owner_->QueryInterface(pfvr::frcDiagId,
                                      reinterpret_cast<void **>(&diag))) ||
        !diag) {
        SetWindowTextW(statusText_, L"Diagnostics interface unavailable");
        return;
    }
    const std::uint32_t format = csv ? 1 : 0;
    std::uint32_t required = 0;
    HRESULT hr = diag->GetTimelineText(format, nullptr, 0, &required);
    if (SUCCEEDED(hr) && required) {
        std::wstring text(required, L'\0');
        hr = diag->GetTimelineText(format, text.data(), required, &required);
        if (SUCCEEDED(hr)) {
            if (required && text.size() >= required)
                text.resize(required - 1);
            wchar_t basePath[MAX_PATH]{};
            GetEnvironmentVariableW(L"LOCALAPPDATA", basePath, MAX_PATH);
            std::wstring directory = std::wstring(basePath) + L"\\PolarisFlow";
            CreateDirectoryW(directory.c_str(), nullptr);
            wchar_t file[MAX_PATH]{};
            swprintf_s(file, L"%ls\\diag-page-%llu.%ls", directory.c_str(),
                       static_cast<unsigned long long>(GetTickCount64()),
                       csv ? L"csv" : L"json");
            const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0,
                                                  nullptr, nullptr);
            if (bytes > 1) {
                std::string utf8(static_cast<std::size_t>(bytes - 1), '\0');
                WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, utf8.data(), bytes, nullptr,
                                    nullptr);
                HANDLE handle = CreateFileW(file, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                            FILE_ATTRIBUTE_NORMAL, nullptr);
                if (handle != INVALID_HANDLE_VALUE) {
                    DWORD written = 0;
                    WriteFile(handle, utf8.data(), static_cast<DWORD>(utf8.size()), &written,
                              nullptr);
                    CloseHandle(handle);
                    wchar_t status[320]{};
                    swprintf_s(status, L"Exported %llu bytes to %ls",
                               static_cast<unsigned long long>(written), file);
                    SetWindowTextW(statusText_, status);
                    diag->Release();
                    return;
                }
            }
        }
    }
    diag->Release();
    SetWindowTextW(statusText_, L"Diagnostics export failed");
}

HRESULT Filter::QueryInterface(REFIID iid, void **out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
#ifdef PF_RENDERER_MODE
    if (std::getenv("POLARISFLOW_FRC_TRACE")) {
        wchar_t line[128]{};
        StringCchPrintfW(line, 128, L"qi: iid=%08lX", static_cast<unsigned long>(iid.Data1));
        noteEvent(line);
    }
#endif
#ifdef PF_RENDERER_MODE
    // The player talks to MPC-VR directly for the video window, aspect ratio and
    // event handling; our filter only owns the input pin and the frame pump.
    if (iid == IID_IVideoWindow || iid == IID_IBasicVideo || iid == IID_IBasicVideo2 ||
        iid == IID_IMediaEvent || iid == IID_IQualityControl || iid == IID_IAMFilterMiscFlags) {
        if (SUCCEEDED(ensureInner())) {
            const HRESULT delegated = inner_->QueryInterface(iid, out);
            if (SUCCEEDED(delegated))
                return delegated;
            wchar_t line[128]{};
            StringCchPrintfW(line, 128, L"qi: inner refused iid=%08lX hr=0x%08lX",
                             static_cast<unsigned long>(iid.Data1),
                             static_cast<unsigned long>(delegated));
            noteEvent(line);
        }
        return E_NOINTERFACE;
    }
#endif
    if (iid == IID_ISpecifyPropertyPages) {
#ifdef PF_RENDERER_MODE
        if (SUCCEEDED(ensureInner()) && SUCCEEDED(inner_->QueryInterface(iid, out)))
            return S_OK;
#endif
        *out = static_cast<ISpecifyPropertyPages *>(new (std::nothrow) Pages);
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    if (iid == pfvr::frcStatusId) {
        *out = static_cast<pfvr::IFrcStatus *>(new (std::nothrow) Status(this));
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    if (iid == pfvr::frcSnapshotId) {
        *out = static_cast<pfvr::IFrcSnapshot *>(this);
        AddRef();
        return S_OK;
    }
    if (iid == pfvr::frcDiagId) {
        *out = static_cast<pfvr::IFrcDiag *>(this);
        AddRef();
        return S_OK;
    }
    if (iid == pfvr::frcPerfId) {
        *out = static_cast<pfvr::IFrcPerf *>(this);
        AddRef();
        return S_OK;
    }
    if (iid == pfvr::frcAlgoId) {
        *out = static_cast<pfvr::IFrcAlgo *>(this);
        AddRef();
        return S_OK;
    }
    if (iid == pfvr::frcControlId) {
        *out = static_cast<pfvr::IFrcControl *>(this);
        AddRef();
        return S_OK;
    }
    if (iid != IID_IUnknown && iid != IID_IBaseFilter && iid != IID_IMediaFilter &&
        iid != IID_IPersist)
#ifdef PF_RENDERER_MODE
    {
        // PotPlayer asks MPC-VR for its own interfaces; let it reach the real
        // renderer for anything we do not implement ourselves.
        if (iid != IID_IUnknown && SUCCEEDED(ensureInner())) {
            const HRESULT delegated = inner_->QueryInterface(iid, out);
            if (SUCCEEDED(delegated))
                return delegated;
        }
        return E_NOINTERFACE;
    }
#else
        return E_NOINTERFACE;
#endif
    *out = static_cast<IBaseFilter *>(this);
    AddRef();
    return S_OK;
}

std::int64_t Filter::perfNowUs() const {
    LARGE_INTEGER counter{}, frequency{};
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    return frequency.QuadPart
               ? static_cast<std::int64_t>(counter.QuadPart * 1000000 / frequency.QuadPart)
               : 0;
}

void Filter::perfAdd(std::uint32_t stage, std::int64_t us) {
    if (stage >= pfvr::frcPerfStageCount)
        return;
    std::lock_guard<std::mutex> lock(perfLock_);
    PerfRing &ring = perfRings_[stage];
    ring.samples[ring.head] = us;
    ring.head = (ring.head + 1) % 128;
    if (ring.count < 128)
        ++ring.count;
}

HRESULT Filter::Read(pfvr::FrcPerfSnapshotV1 *out) {
    if (!out)
        return E_POINTER;
    const std::uint32_t requested = out->size;
    if (requested != 0 && requested < sizeof(pfvr::FrcPerfSnapshotV1))
        return E_INVALIDARG;
    pfvr::FrcPerfSnapshotV1 snapshot{};
    snapshot.size = sizeof(snapshot);
    snapshot.version = 1;
    {
        std::lock_guard<std::mutex> lock(perfLock_);
        for (std::uint32_t stage = 0; stage < pfvr::frcPerfStageCount; ++stage) {
            const PerfRing &ring = perfRings_[stage];
            if (!ring.count)
                continue;
            pfvr::FrcPerfStageV1 &entry = snapshot.stages[stage];
            entry.samples = ring.count;
            entry.valid = 1;
            entry.lastUs = ring.samples[(ring.head + 127) % 128];
            std::int64_t values[128]{};
            std::int64_t sum = 0, maximum = 0;
            for (std::uint32_t i = 0; i < ring.count; ++i) {
                values[i] = ring.samples[i];
                sum += values[i];
                if (values[i] > maximum)
                    maximum = values[i];
            }
            std::sort(values, values + ring.count);
            entry.avgUs = sum / ring.count;
            entry.maxUs = maximum;
            entry.p95Us = values[std::min<std::uint32_t>(ring.count - 1, ring.count * 95 / 100)];
        }
        snapshot.stages[pfvr::frcPerfLockWait].cpu = 1;
        snapshot.stages[pfvr::frcPerfGenerate].cpu = 1;
        snapshot.stages[pfvr::frcPerfDeliver].cpu = 0;
        snapshot.stages[pfvr::frcPerfPaceWait].cpu = 0;
    }
    {
        std::lock_guard<std::mutex> lock(pipelineLock_);
        if (format_.valid) {
            snapshot.frameBytes = static_cast<std::uint64_t>(format_.stride) *
                                  static_cast<std::uint64_t>(format_.size.height) * 3 / 2;
            snapshot.bufferedFrames = 2 + pending_.size();
            snapshot.estimatedBytes = snapshot.frameBytes * snapshot.bufferedFrames;
            snapshot.memoryValid = 1;
        }
    }
    LARGE_INTEGER counter{}, frequency{};
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    snapshot.qpcMs = frequency.QuadPart
                         ? static_cast<std::uint64_t>(counter.QuadPart * 1000 / frequency.QuadPart)
                         : 0;
    const std::size_t bytes = requested ? requested : sizeof(snapshot);
    const std::size_t copy = std::min(bytes, sizeof(snapshot));
    std::memcpy(out, &snapshot, copy);
    out->size = static_cast<std::uint32_t>(copy);
    return S_OK;
}

HRESULT Filter::Read(pfvr::FrcAlgoSnapshotV1 *out) {
    if (!out)
        return E_POINTER;
    const std::uint32_t requested = out->size;
    if (requested != 0 && requested < sizeof(pfvr::FrcAlgoSnapshotV1))
        return E_INVALIDARG;
    pfvr::FrcAlgoSnapshotV1 snapshot{};
    snapshot.size = sizeof(snapshot);
    snapshot.version = 1;
    {
        std::lock_guard<std::mutex> lock(pipelineLock_);
        if (algoValid_) {
            snapshot.phase = algoStats_.phase;
            snapshot.cut = algoStats_.cut ? 1 : 0;
            snapshot.same = algoStats_.same ? 1 : 0;
            snapshot.valid |= 1 | 16;
            if (algoStats_.blocks > 0) {
                snapshot.blocks = algoStats_.blocks;
                snapshot.meanX = algoStats_.meanX;
                snapshot.meanY = algoStats_.meanY;
                snapshot.residual = algoStats_.residual;
                snapshot.confidence = algoStats_.confidence;
                snapshot.valid |= 2 | 4 | 8;
            }
        }
    }
    const std::size_t bytes = requested ? requested : sizeof(snapshot);
    const std::size_t copy = std::min(bytes, sizeof(snapshot));
    std::memcpy(out, &snapshot, copy);
    out->size = static_cast<std::uint32_t>(copy);
    return S_OK;
}

void Filter::validateConfigLocked(const pfvr::FrcConfigV1 &config,
                                  pfvr::FrcValidationV1 &result) {
    result = {};
    result.size = sizeof(result);
    result.version = 1;
    result.revision = controlRevision_;
    if (config.enabled > 1) {
        wcscpy_s(result.reason, L"enabled must be 0 or 1");
        return;
    }
    if (config.gpu > 1) {
        wcscpy_s(result.reason, L"gpu must be 0 or 1");
        return;
    }
    if (config.mode > 1) {
        wcscpy_s(result.reason, L"mode must be 0 or 1");
        return;
    }
    if (config.radius < 1 || config.radius > 8) {
        wcscpy_s(result.reason, L"radius must be 1..8");
        return;
    }
    if (config.instanceId != 0 && config.instanceId != instanceId_) {
        wcscpy_s(result.reason, L"instance mismatch");
        return;
    }
    if (config.expectedRevision != 0 && config.expectedRevision != controlRevision_) {
        wcscpy_s(result.reason, L"stale revision");
        return;
    }
    result.ok = 1;
    const bool same = config.enabled == controlActive_.enabled &&
                      config.radius == controlActive_.radius &&
                      config.mode == controlActive_.mode && config.gpu == controlActive_.gpu;
    if (config.gpu != controlActive_.gpu) {
        result.requiresReconnect = 1;
        wcscpy_s(result.reason, L"GPU backend change requires reconnect");
    } else if (config.mode != controlActive_.mode) {
        result.requiresReconnect = 1;
        wcscpy_s(result.reason, L"pyramid mode requires reconnect");
    } else if (!same) {
        wcscpy_s(result.reason, L"hot apply at frame boundary");
    }
}

HRESULT Filter::GetCapabilities(pfvr::FrcStageDescriptorV1 *stages, std::uint32_t capacity,
                                std::uint32_t *count, std::uint32_t *total) {
    pfvr::FrcStageDescriptorV1 descriptor{};
    descriptor.size = sizeof(descriptor);
    descriptor.version = 1;
    wcscpy_s(descriptor.stageId, L"frc");
    descriptor.algorithmVersion = 1;
    std::uint32_t bits = 8;
    {
        std::lock_guard<std::mutex> lock(pipelineLock_);
        if (format_.valid)
            bits = static_cast<std::uint32_t>(format_.bits);
    }
    {
        std::lock_guard<std::mutex> lock(controlLock_);
        wcsncpy_s(descriptor.backend, backend_.c_str(), _TRUNCATE);
        descriptor.inputFormat = bits == 10 ? 1 : 0;
        descriptor.outputFormat = 0;
        descriptor.bitDepth = 8;
        descriptor.multiplierNum = static_cast<std::uint32_t>(target_.num);
        descriptor.multiplierDen = static_cast<std::uint32_t>(target_.den);
        descriptor.historyFrames = 1;
        descriptor.memoryLimitBytes = 512ull * 1024 * 1024;
        descriptor.paramCount = 4;
        wcscpy_s(descriptor.params[0].id, L"enabled");
        descriptor.params[0].type = 0;
        descriptor.params[0].minimum = 0;
        descriptor.params[0].maximum = 1;
        descriptor.params[0].step = 1;
        descriptor.params[0].defaultValue = static_cast<std::int32_t>(controlActive_.enabled);
        wcscpy_s(descriptor.params[1].id, L"mode");
        descriptor.params[1].type = 1;
        descriptor.params[1].minimum = 0;
        descriptor.params[1].maximum = 1;
        descriptor.params[1].step = 1;
        wcscpy_s(descriptor.params[2].id, L"radius");
        descriptor.params[2].type = 1;
        descriptor.params[2].minimum = 1;
        descriptor.params[2].maximum = 8;
        descriptor.params[2].step = 1;
        descriptor.params[2].defaultValue = 4;
        wcscpy_s(descriptor.params[3].id, L"gpu");
        descriptor.params[3].type = 0;
        descriptor.params[3].minimum = 0;
        descriptor.params[3].maximum = 1;
        descriptor.params[3].step = 1;
        descriptor.params[3].defaultValue = static_cast<std::int32_t>(controlActive_.gpu);
    }
    const std::uint32_t copied = stages ? std::min(capacity, 1u) : 0u;
    if (stages && copied)
        stages[0] = descriptor;
    if (count)
        *count = copied;
    if (total)
        *total = 1;
    return S_OK;
}

bool Filter::rebuildPipelineLocked(const pfvr::FrcConfigV1 &config) {
    if (!format_.valid)
        return false;
    try {
        if (config.enabled) {
            auto next = std::make_unique<frc::Pipeline>(
                format_.size, source_, target_, Mode::Balanced,
                static_cast<int>(config.radius), *matcher_);
            pipeline_ = std::move(next);
            enabled_ = true;
            radius_ = static_cast<int>(config.radius);
            passthroughSegment_ = false;
            deviceFallback_ = false;
        } else {
            enabled_ = false;
            pipeline_.reset();
        }
        pending_.clear();
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

HRESULT Filter::GetActive(pfvr::FrcActiveV1 *out) {
    if (!out)
        return E_POINTER;
    if (out->size != 0 && out->size < sizeof(pfvr::FrcActiveV1))
        return E_INVALIDARG;
    pfvr::FrcActiveV1 active{};
    active.size = sizeof(active);
    active.version = 1;
    {
        std::lock_guard<std::mutex> lock(controlLock_);
        active.revision = controlRevision_;
        active.source = controlSource_;
        active.config = controlActive_;
        active.config.instanceId = instanceId_;
        active.config.expectedRevision = controlRevision_;
    }
    const std::size_t bytes = out->size ? out->size : sizeof(active);
    const std::size_t copy = std::min(bytes, sizeof(active));
    std::memcpy(out, &active, copy);
    out->size = static_cast<std::uint32_t>(copy);
    return S_OK;
}

HRESULT Filter::Validate(const pfvr::FrcConfigV1 *config, pfvr::FrcValidationV1 *result) {
    if (!config || !result)
        return E_POINTER;
    if ((config->size != 0 && config->size < sizeof(pfvr::FrcConfigV1)) ||
        (result->size != 0 && result->size < sizeof(pfvr::FrcValidationV1)))
        return E_INVALIDARG;
    std::lock_guard<std::mutex> lock(controlLock_);
    validateConfigLocked(*config, *result);
    return S_OK;
}

HRESULT Filter::BeginPreview(const pfvr::FrcConfigV1 *config, pfvr::FrcValidationV1 *result,
                             std::uint32_t *previewId) {
    if (!config || !result || !previewId)
        return E_POINTER;
    if (config->size != 0 && config->size < sizeof(pfvr::FrcConfigV1))
        return E_INVALIDARG;
    std::lock_guard<std::mutex> lock(controlLock_);
    validateConfigLocked(*config, *result);
    if (!result->ok) {
        *previewId = 0;
        return S_OK;
    }
    pfvr::FrcConfigV1 copy = *config;
    copy.instanceId = instanceId_;
    copy.expectedRevision = controlRevision_;
    const std::uint32_t id = nextPreviewId_++;
    previews_[id] = copy;
    *previewId = id;
    return S_OK;
}

HRESULT Filter::Apply(std::uint32_t previewId, pfvr::FrcApplyV1 *result) {
    if (!result)
        return E_POINTER;
    result->ok = 0;
    result->requiresReconnect = 0;
    result->revision = 0;
    result->reason[0] = 0;
    std::lock_guard<std::mutex> lock(controlLock_);
    const auto found = previews_.find(previewId);
    if (found == previews_.end()) {
        wcscpy_s(result->reason, L"preview not found");
        result->revision = controlRevision_;
        return S_OK;
    }
    pfvr::FrcValidationV1 check{};
    check.size = sizeof(check);
    validateConfigLocked(found->second, check);
    result->revision = controlRevision_;
    if (!check.ok) {
        wcsncpy_s(result->reason, check.reason, _TRUNCATE);
        return S_OK;
    }
    if (check.requiresReconnect) {
        result->requiresReconnect = 1;
        wcsncpy_s(result->reason, check.reason, _TRUNCATE);
        return S_OK;
    }
    const bool same = (found->second.enabled != 0) == enabled_.load() &&
                      found->second.radius == controlActive_.radius &&
                      found->second.mode == controlActive_.mode &&
                      found->second.gpu == controlActive_.gpu;
    if (!same) {
        std::lock_guard<std::mutex> pipelineLock(pipelineLock_);
        if (!rebuildPipelineLocked(found->second)) {
            wcscpy_s(result->reason, L"pipeline rebuild failed; keeping active config");
            result->revision = controlRevision_;
            return S_OK;
        }
    }
    controlActive_ = found->second;
    controlActive_.expectedRevision = controlRevision_ + 1;
    ++controlRevision_;
    controlSource_ = pfvr::frcSourceControl;
    SavedConfig saved{};
    saved.revision = controlRevision_;
    saved.enabled = controlActive_.enabled;
    saved.mode = controlActive_.mode;
    saved.radius = controlActive_.radius;
    saved.gpu = controlActive_.gpu;
    storeSavedConfig(saved);
    publishInstance();
    previews_.erase(found);
    result->ok = 1;
    result->revision = controlRevision_;
    wcscpy_s(result->reason, L"applied");
    return S_OK;
}

HRESULT Filter::Cancel(std::uint32_t previewId) {
    std::lock_guard<std::mutex> lock(controlLock_);
    previews_.erase(previewId);
    return S_OK;
}

void Filter::noteSynthesisFailure(const wchar_t *reason) {
    deviceFallback_ = true;
    ++synthesisFailures_;
    lastFailureQpcMs_ = diagNowMs();
    {
        std::lock_guard<std::mutex> lock(healthLock_);
        failureReason_ = reason ? reason : L"synthesis failure";
    }
    // Degrade to passthrough for the rest of this segment and keep it disabled
    // until an explicit Apply rebuilds the pipeline.
    enabled_ = false;
    passthroughSegment_ = true;
    noteEvent(reason ? reason : L"synthesis failure");
}

HRESULT Filter::GetHealth(pfvr::FrcHealthV1 *out) {
    if (!out)
        return E_POINTER;
    if (out->size != 0 && out->size < sizeof(pfvr::FrcHealthV1))
        return E_INVALIDARG;
    pfvr::FrcHealthV1 health{};
    health.size = sizeof(health);
    health.version = 1;
    health.fallbackActive = deviceFallback_.load() ? 1 : 0;
    health.synthesisFailures = synthesisFailures_.load();
    health.lastFailureQpcMs = lastFailureQpcMs_.load();
    {
        std::lock_guard<std::mutex> lock(healthLock_);
        wcsncpy_s(health.reason, failureReason_.c_str(), _TRUNCATE);
    }
    const std::size_t bytes = out->size ? out->size : sizeof(health);
    const std::size_t copy = std::min(bytes, sizeof(health));
    std::memcpy(out, &health, copy);
    out->size = static_cast<std::uint32_t>(copy);
    return S_OK;
}

HRESULT Filter::SaveForNextLaunch(const pfvr::FrcConfigV1 *config, pfvr::FrcApplyV1 *result) {
    if (!config || !result)
        return E_POINTER;
    if (config->size != 0 && config->size < sizeof(pfvr::FrcConfigV1))
        return E_INVALIDARG;
    result->ok = 0;
    result->requiresReconnect = 0;
    result->revision = 0;
    result->reason[0] = 0;
    std::lock_guard<std::mutex> lock(controlLock_);
    pfvr::FrcValidationV1 check{};
    check.size = sizeof(check);
    validateConfigLocked(*config, check);
    result->revision = controlRevision_;
    if (!check.ok) {
        wcsncpy_s(result->reason, check.reason, _TRUNCATE);
        return S_OK;
    }
    if (!check.requiresReconnect) {
        wcscpy_s(result->reason, L"nothing to defer; config is hot-applicable");
        return S_OK;
    }
    SavedConfig saved{};
    saved.revision = controlRevision_ + 1;
    saved.enabled = config->enabled;
    saved.mode = config->mode;
    saved.radius = config->radius;
    saved.gpu = config->gpu;
    if (!storeSavedConfig(saved)) {
        wcscpy_s(result->reason, L"could not write the saved config");
        return S_OK;
    }
    result->ok = 1;
    result->requiresReconnect = 1;
    result->revision = saved.revision;
    wcscpy_s(result->reason, L"saved for next launch");
    return S_OK;
}

void Filter::startChannel() {
    if (channel_.running())
        return;
    channel_.start(
        GetCurrentProcessId(), instanceId_,
        [this](const pfvr::ChannelRequest &request, pfvr::ChannelResponse &response) {
            if (request.command == pfvr::channelGetActive) {
                response.active.size = sizeof(response.active);
                GetActive(&response.active);
            } else if (request.command == pfvr::channelGetHealth) {
                response.health.size = sizeof(response.health);
                GetHealth(&response.health);
            } else if (request.command == pfvr::channelGetOsd) {
                response.osd.size = sizeof(response.osd);
                GetOsdState(&response.osd);
            } else if (request.command == pfvr::channelGetAlgo) {
                response.algo.size = sizeof(response.algo);
                Read(&response.algo);
            } else if (request.command == pfvr::channelBeginPreview) {
                pfvr::FrcConfigV1 config{};
                config.size = sizeof(config);
                config.instanceId = instanceId_;
                config.expectedRevision = request.expectedRevision;
                config.enabled = request.enabled;
                config.mode = request.mode;
                config.radius = request.radius;
                config.gpu = request.gpu;
                pfvr::FrcValidationV1 validation{};
                validation.size = sizeof(validation);
                std::uint32_t preview = 0;
                const HRESULT hr = BeginPreview(&config, &validation, &preview);
                response.validation = validation;
                response.previewId = preview;
                response.status = SUCCEEDED(hr) && validation.ok ? 0 : 1;
            } else if (request.command == pfvr::channelApply) {
                pfvr::FrcApplyV1 apply{};
                apply.size = sizeof(apply);
                const HRESULT hr = Apply(request.previewId, &apply);
                response.apply = apply;
                response.status = SUCCEEDED(hr) && apply.ok ? 0 : 1;
            } else if (request.command == pfvr::channelCancel) {
                Cancel(request.previewId);
                response.status = 0;
            } else if (request.command == pfvr::channelGetDiag) {
                std::uint32_t count = 0, total = 0, records = 0;
                GetTimeline(nullptr, 0, &count, &total);
                GetRecordCount(&records);
                response.segments = total;
                response.records = records;
                response.status = 0;
            } else if (request.command == pfvr::channelExportDiag) {
                const std::uint32_t format = request.format == 1 ? 1 : 0;
                std::uint32_t required = 0;
                std::wstring text;
                if (SUCCEEDED(GetTimelineText(format, nullptr, 0, &required)) && required) {
                    text.resize(required);
                    if (SUCCEEDED(GetTimelineText(format, text.data(), required, &required))) {
                        if (required && text.size() >= required)
                            text.resize(required - 1);
                    } else {
                        text.clear();
                    }
                }
                if (!text.empty()) {
                    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0,
                                                          nullptr, nullptr);
                    if (bytes > 1) {
                        std::string utf8(static_cast<std::size_t>(bytes - 1), '\0');
                        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, utf8.data(), bytes,
                                            nullptr, nullptr);
                        std::wstring directory;
                        if (const wchar_t *overrideDir = _wgetenv(L"POLARISFLOW_DIAG_DIR");
                            overrideDir && *overrideDir)
                            directory = overrideDir;
                        else {
                            wchar_t base[MAX_PATH]{};
                            GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
                            directory = std::wstring(base) + L"\\PolarisFlow";
                        }
                        wchar_t file[MAX_PATH]{};
                        swprintf_s(file, L"%ls\\diag-channel-%llu.%ls", directory.c_str(),
                                   static_cast<unsigned long long>(GetTickCount64()),
                                   format == 1 ? L"csv" : L"json");
                        if (pfvr::writeFileAtomic(file, utf8.data(), utf8.size())) {
                            wcscpy_s(response.path, file);
                            response.status = 0;
                        } else {
                            response.status = 1;
                        }
                    }
                }
            } else {
                response.status = 1;
            }
        },
        [this](std::uint32_t preview) { Cancel(preview); });
}

void Filter::publishInstance() {
    pfvr::InstanceRecord record{};
    record.pid = GetCurrentProcessId();
    record.instanceId = instanceId_;
    record.revision = controlRevision_;
    record.qpcMs = diagNowMs();
    pfvr::writeInstance(record);
}

HRESULT Filter::GetOsdState(pfvr::FrcOsdStateV1 *out) {
    if (!out)
        return E_POINTER;
    if (out->size != 0 && out->size < sizeof(pfvr::FrcOsdStateV1))
        return E_INVALIDARG;
    pfvr::FrcOsdStateV1 state{};
    state.size = sizeof(state);
    state.version = 1;
#ifdef PF_RENDERER_MODE
    {
        std::lock_guard<std::mutex> lock(controlLock_);
        state.enabled = osdEnabled_ ? 1 : 0;
        state.visible = (osdEnabled_ && osd_ && osd_->visible()) ? 1 : 0;
        wcsncpy_s(state.hotkey, osdHotkey_, _TRUNCATE);
    }
#endif
    const std::size_t bytes = out->size ? out->size : sizeof(state);
    const std::size_t copy = std::min(bytes, sizeof(state));
    std::memcpy(out, &state, copy);
    out->size = static_cast<std::uint32_t>(copy);
    return S_OK;
}

std::uint64_t Filter::diagNowMs() const {
    LARGE_INTEGER counter{}, frequency{};
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    return frequency.QuadPart
               ? static_cast<std::uint64_t>(counter.QuadPart * 1000 / frequency.QuadPart)
               : 0;
}

void Filter::diagFinalizeLocked(std::uint64_t) {
    if (!diagCapture_)
        return;
    if (diagCaptureIndex_ < diagRecords_.size()) {
        diagRecords_[diagCaptureIndex_].t1 = diagCaptureEnd_;
        diagRecords_[diagCaptureIndex_].events = diagCaptureEvents_;
    }
    diagCapture_ = false;
}

void Filter::diagAdd(std::uint32_t type, std::int64_t a, std::int64_t b) {
    const std::uint64_t now = diagNowMs();
    std::lock_guard<std::mutex> lock(diagLock_);
    DiagEvent event{now, type, a, b};
    diagRing_[diagHead_] = event;
    diagHead_ = (diagHead_ + 1) % diagRingCapacity;
    if (diagCount_ < diagRingCapacity)
        ++diagCount_;
    if (diagCapture_) {
        if (now <= diagCaptureEnd_) {
            diagCaptureEvents_.push_back(event);
            if (diagCaptureIndex_ < diagRecords_.size())
                diagRecords_[diagCaptureIndex_].events.push_back(event);
        } else {
            diagFinalizeLocked(now);
        }
    }
}

void Filter::diagAnomaly(std::uint32_t reason) {
    const std::uint64_t now = diagNowMs();
    std::lock_guard<std::mutex> lock(diagLock_);
    if (diagCapture_) {
        if (now + 5000 > diagCaptureEnd_)
            diagCaptureEnd_ = now + 5000;
        if (diagCaptureIndex_ < diagRecords_.size())
            diagRecords_[diagCaptureIndex_].t1 = diagCaptureEnd_;
        return;
    }
    diagCapture_ = true;
    diagCaptureStart_ = now > 5000 ? now - 5000 : 0;
    diagCaptureEnd_ = now + 5000;
    diagCaptureReason_ = reason;
    diagCaptureSegment_ = diagCurrent_;
    diagCaptureEvents_.clear();
    for (std::uint32_t i = 0; i < diagCount_; ++i) {
        const std::uint32_t index =
            (diagHead_ + diagRingCapacity - diagCount_ + i) % diagRingCapacity;
        const DiagEvent &event = diagRing_[index];
        if (event.qpcMs >= diagCaptureStart_ && event.qpcMs <= now)
            diagCaptureEvents_.push_back(event);
    }
    DiagRecord record{};
    record.reason = diagCaptureReason_;
    record.t0 = diagCaptureStart_;
    record.t1 = diagCaptureEnd_;
    record.segment = diagCaptureSegment_;
    record.events = diagCaptureEvents_;
    diagRecords_.push_back(std::move(record));
    if (diagRecords_.size() > 8) {
        diagRecords_.erase(diagRecords_.begin());
    }
    diagCaptureIndex_ = diagRecords_.size() - 1;
}

void Filter::diagBeginSegmentLocked() {
    diagCurrent_ = {};
    diagCurrent_.size = sizeof(pfvr::FrcSegmentV1);
    diagCurrent_.version = 1;
    diagCurrent_.startQpcMs = diagNowMs();
    diagCurrent_.segmentStart100ns = baseKnown_ ? baseTime_ : 0;
    diagCurrent_.rate = 1.0;
    diagCurrent_.path = format_.bytesPerSample > 1 ? pfvr::frcPathTenBitPassthrough
                        : (enabled_ ? pfvr::frcPathInterpolated : pfvr::frcPathPassthrough);
    diagCurrent_.bits = static_cast<std::uint32_t>(format_.bits);
    diagSegmentOpen_ = true;
}

void Filter::diagCloseSegmentLocked(std::uint32_t flags) {
    if (!diagSegmentOpen_)
        return;
    diagCurrent_.endQpcMs = diagNowMs();
    diagCurrent_.flags = flags;
    diagSegments_.push_back(diagCurrent_);
    if (diagSegments_.size() > 64)
        diagSegments_.erase(diagSegments_.begin());
    diagSegmentOpen_ = false;
}

std::wstring Filter::diagSegmentJson(const pfvr::FrcSegmentV1 &segment) {
    wchar_t buffer[512]{};
    swprintf_s(buffer,
               L"{\"start_ms\":%llu,\"end_ms\":%llu,\"segment_start_100ns\":%lld,"
               L"\"rate\":%.3f,\"in\":%llu,\"out\":%llu,\"rejected\":%llu,\"failed\":%llu,"
               L"\"cancelled\":%llu,\"late_max_us\":%lld,\"path\":%u,\"bits\":%u,\"flags\":%u}",
               static_cast<unsigned long long>(segment.startQpcMs),
               static_cast<unsigned long long>(segment.endQpcMs),
               static_cast<long long>(segment.segmentStart100ns), segment.rate,
               static_cast<unsigned long long>(segment.framesIn),
               static_cast<unsigned long long>(segment.framesOut),
               static_cast<unsigned long long>(segment.rejected),
               static_cast<unsigned long long>(segment.failed),
               static_cast<unsigned long long>(segment.cancelled),
               static_cast<long long>(segment.lateMaxUs), segment.path, segment.bits,
               segment.flags);
    return buffer;
}

std::wstring Filter::diagRecordJson(const DiagRecord &record) {
    std::wstring text = L"{\"reason\":" + std::to_wstring(record.reason) + L",\"t0_ms\":" +
                        std::to_wstring(record.t0) + L",\"t1_ms\":" + std::to_wstring(record.t1) +
                        L",\"segment\":" + diagSegmentJson(record.segment) + L",\"events\":[";
    bool first = true;
    for (const DiagEvent &event : record.events) {
        if (!first)
            text += L",";
        first = false;
        text += L"[" + std::to_wstring(event.qpcMs) + L"," + std::to_wstring(event.type) + L"," +
                std::to_wstring(event.a) + L"," + std::to_wstring(event.b) + L"]";
    }
    text += L"]}";
    return text;
}

HRESULT Filter::GetTimeline(pfvr::FrcSegmentV1 *segments, std::uint32_t capacity,
                            std::uint32_t *count, std::uint32_t *total) {
    std::lock_guard<std::mutex> lock(diagLock_);
    const std::uint32_t available = static_cast<std::uint32_t>(
        diagSegments_.size() + (diagSegmentOpen_ ? 1 : 0));
    if (total)
        *total = available;
    const std::uint32_t copy = segments ? std::min(capacity, available) : 0;
    for (std::uint32_t i = 0; i < copy; ++i) {
        segments[i] = i < diagSegments_.size() ? diagSegments_[i] : diagCurrent_;
        segments[i].size = sizeof(pfvr::FrcSegmentV1);
        segments[i].version = 1;
    }
    if (count)
        *count = copy;
    return S_OK;
}

HRESULT Filter::GetTimelineText(std::uint32_t format, wchar_t *buffer, std::uint32_t chars,
                                std::uint32_t *required) {
    std::vector<pfvr::FrcSegmentV1> segments;
    {
        std::lock_guard<std::mutex> lock(diagLock_);
        segments = diagSegments_;
        if (diagSegmentOpen_)
            segments.push_back(diagCurrent_);
    }
    std::wstring text;
    if (format == 1) {
        text = L"start_ms,end_ms,segment_start_100ns,rate,in,out,rejected,failed,cancelled,"
               L"late_max_us,path,bits,flags\n";
        for (const auto &segment : segments) {
            wchar_t line[256]{};
            swprintf_s(line, L"%llu,%llu,%lld,%.3f,%llu,%llu,%llu,%llu,%llu,%lld,%u,%u,%u\n",
                       static_cast<unsigned long long>(segment.startQpcMs),
                       static_cast<unsigned long long>(segment.endQpcMs),
                       static_cast<long long>(segment.segmentStart100ns), segment.rate,
                       static_cast<unsigned long long>(segment.framesIn),
                       static_cast<unsigned long long>(segment.framesOut),
                       static_cast<unsigned long long>(segment.rejected),
                       static_cast<unsigned long long>(segment.failed),
                       static_cast<unsigned long long>(segment.cancelled),
                       static_cast<long long>(segment.lateMaxUs), segment.path, segment.bits,
                       segment.flags);
            text += line;
        }
    } else {
        text = L"{\"version\":1,\"segments\":[";
        for (std::size_t i = 0; i < segments.size(); ++i) {
            if (i)
                text += L",";
            text += diagSegmentJson(segments[i]);
        }
        text += L"]}";
    }
    const std::uint32_t needed = static_cast<std::uint32_t>(text.size() + 1);
    if (required)
        *required = needed;
    if (!buffer)
        return S_OK;
    if (chars < needed)
        return E_OUTOFMEMORY;
    std::memcpy(buffer, text.c_str(), needed * sizeof(wchar_t));
    return S_OK;
}

HRESULT Filter::GetRecordCount(std::uint32_t *count) {
    if (!count)
        return E_POINTER;
    const std::uint64_t now = diagNowMs();
    std::lock_guard<std::mutex> lock(diagLock_);
    if (diagCapture_ && now > diagCaptureEnd_)
        diagFinalizeLocked(now);
    *count = static_cast<std::uint32_t>(diagRecords_.size());
    return S_OK;
}

HRESULT Filter::GetRecordInfo(std::uint32_t index, pfvr::FrcRecordInfoV1 *info) {
    if (!info)
        return E_POINTER;
    const std::uint64_t now = diagNowMs();
    std::lock_guard<std::mutex> lock(diagLock_);
    if (diagCapture_ && now > diagCaptureEnd_)
        diagFinalizeLocked(now);
    if (index >= diagRecords_.size())
        return E_INVALIDARG;
    const DiagRecord &record = diagRecords_[index];
    pfvr::FrcRecordInfoV1 out{};
    out.size = sizeof(out);
    out.version = 1;
    out.reason = record.reason;
    out.events = static_cast<std::uint32_t>(record.events.size());
    out.t0Ms = record.t0;
    out.t1Ms = record.t1;
    *info = out;
    return S_OK;
}

HRESULT Filter::GetRecordText(std::uint32_t index, std::uint32_t format, wchar_t *buffer,
                              std::uint32_t chars, std::uint32_t *required) {
    std::wstring text;
    {
        const std::uint64_t now = diagNowMs();
        std::lock_guard<std::mutex> lock(diagLock_);
        if (diagCapture_ && now > diagCaptureEnd_)
            diagFinalizeLocked(now);
        if (index >= diagRecords_.size())
            return E_INVALIDARG;
        const DiagRecord &record = diagRecords_[index];
        if (format == 1) {
            text = L"reason,event_ms,type,a,b\n";
            for (const DiagEvent &event : record.events) {
                wchar_t line[128]{};
                swprintf_s(line, L"%u,%llu,%u,%lld,%lld\n", record.reason,
                           static_cast<unsigned long long>(event.qpcMs), event.type,
                           static_cast<long long>(event.a), static_cast<long long>(event.b));
                text += line;
            }
        } else {
            text = diagRecordJson(record);
        }
    }
    const std::uint32_t needed = static_cast<std::uint32_t>(text.size() + 1);
    if (required)
        *required = needed;
    if (!buffer)
        return S_OK;
    if (chars < needed)
        return E_OUTOFMEMORY;
    std::memcpy(buffer, text.c_str(), needed * sizeof(wchar_t));
    return S_OK;
}

HRESULT Filter::GetRecordReplayText(std::uint32_t index, wchar_t *buffer, std::uint32_t chars,
                                    std::uint32_t *required) {
    std::wstring text;
    {
        const std::uint64_t now = diagNowMs();
        std::lock_guard<std::mutex> lock(diagLock_);
        if (diagCapture_ && now > diagCaptureEnd_)
            diagFinalizeLocked(now);
        if (index >= diagRecords_.size())
            return E_INVALIDARG;
        const DiagRecord &record = diagRecords_[index];
        wchar_t header[512]{};
        swprintf_s(header,
                   L"version 1\nreason %u\nsegment path=%u bits=%u rate=%.3f flags=%u "
                   L"in=%llu out=%llu rejected=%llu failed=%llu cancelled=%llu late_max_us=%lld\n"
                   L"events %u\n",
                   record.reason, record.segment.path, record.segment.bits, record.segment.rate,
                   record.segment.flags,
                   static_cast<unsigned long long>(record.segment.framesIn),
                   static_cast<unsigned long long>(record.segment.framesOut),
                   static_cast<unsigned long long>(record.segment.rejected),
                   static_cast<unsigned long long>(record.segment.failed),
                   static_cast<unsigned long long>(record.segment.cancelled),
                   static_cast<long long>(record.segment.lateMaxUs),
                   static_cast<unsigned int>(record.events.size()));
        text = header;
        for (const DiagEvent &event : record.events) {
            const std::uint64_t offset = event.qpcMs > record.t0 ? event.qpcMs - record.t0 : 0;
            wchar_t line[160]{};
            swprintf_s(line, L"event %llu %u %lld %lld\n",
                       static_cast<unsigned long long>(offset), event.type,
                       static_cast<long long>(event.a), static_cast<long long>(event.b));
            text += line;
        }
    }
    const std::uint32_t needed = static_cast<std::uint32_t>(text.size() + 1);
    if (required)
        *required = needed;
    if (!buffer)
        return S_OK;
    if (chars < needed)
        return E_OUTOFMEMORY;
    std::memcpy(buffer, text.c_str(), needed * sizeof(wchar_t));
    return S_OK;
}

HRESULT Filter::MarkNow() {
    diagAdd(diagMark);
    diagAnomaly(diagMark);
    return S_OK;
}

HRESULT Filter::Read(pfvr::FrcSnapshotV1 *out) {
    if (!out)
        return E_POINTER;
    const std::uint32_t requested = out->size;
    if (requested != 0 && requested < sizeof(pfvr::FrcSnapshotV1))
        return E_INVALIDARG;

    pfvr::FrcSnapshotV1 snapshot{};
    snapshot.size = sizeof(pfvr::FrcSnapshotV1);
    snapshot.version = 2;
    snapshot.valid = pfvr::frcValidCounters;
    snapshot.framesIn = framesIn_.load();
    snapshot.framesOut = framesOut_.load();
    snapshot.rejected = rejected_.load();
    snapshot.failed = failedFrames_.load();
    snapshot.cancelled = cancelled_.load();
    if (lateSamples_.load()) {
        snapshot.valid |= pfvr::frcValidLate;
        snapshot.lateLastUs = lateLastUs_.load();
        snapshot.lateMaxUs = lateMaxUs_.load();
        snapshot.lateSamples = lateSamples_.load();
    }
    {
        std::lock_guard<std::mutex> lock(pipelineLock_);
        if (format_.valid) {
            snapshot.valid |= pfvr::frcValidPath | pfvr::frcValidRates;
            snapshot.bits = static_cast<std::uint32_t>(format_.bits);
            snapshot.path = format_.bytesPerSample > 1 ? pfvr::frcPathTenBitPassthrough
                            : (enabled_ ? pfvr::frcPathInterpolated : pfvr::frcPathPassthrough);
            snapshot.sourceNum = static_cast<std::uint32_t>(source_.num);
            snapshot.sourceDen = static_cast<std::uint32_t>(source_.den);
            snapshot.targetNum = static_cast<std::uint32_t>(target_.num);
            snapshot.targetDen = static_cast<std::uint32_t>(target_.den);
            snapshot.width = static_cast<std::uint32_t>(format_.size.width);
            snapshot.height = static_cast<std::uint32_t>(format_.size.height);
            snapshot.stride = static_cast<std::uint32_t>(format_.stride);
            snapshot.radius = static_cast<std::uint32_t>(radius_);
            wcscpy_s(snapshot.backend, backend_.c_str());
            snapshot.valid |= pfvr::frcValidBackend;
        }
    }
#ifdef PF_RENDERER_MODE
    if (inner_) {
        IQualProp *quality = nullptr;
        if (SUCCEEDED(inner_->QueryInterface(iidQualProp,
                                             reinterpret_cast<void **>(&quality))) &&
            quality) {
            int value = 0;
            if (SUCCEEDED(quality->get_FramesDrawn(&value))) {
                snapshot.framesDrawn = static_cast<std::uint64_t>(value > 0 ? value : 0);
                snapshot.valid |= pfvr::frcValidRenderer;
            }
            if (SUCCEEDED(quality->get_FramesDroppedInRenderer(&value)) && value > 0)
                snapshot.framesDroppedInRenderer = static_cast<std::uint64_t>(value);
            if (SUCCEEDED(quality->get_Jitter(&value)))
                snapshot.jitterMs = value;
            if (SUCCEEDED(quality->get_AvgSyncOffset(&value)))
                snapshot.syncOffsetMs = value;
            quality->Release();
        }
    }
#endif
    LARGE_INTEGER counter{}, frequency{};
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    snapshot.sampleQpc100ns =
        frequency.QuadPart
            ? static_cast<std::uint64_t>(counter.QuadPart) * 10000000ull /
                  static_cast<std::uint64_t>(frequency.QuadPart)
            : 0;

    const std::size_t bytes = requested ? requested : sizeof(snapshot);
    const std::size_t copy = std::min(bytes, sizeof(snapshot));
    std::memcpy(out, &snapshot, copy);
    out->size = static_cast<std::uint32_t>(copy);
    return S_OK;
}

HRESULT Filter::configure(const AM_MEDIA_TYPE *type) {
    Format format;
    Rate source{24, 1};
    if (!parseFormat(type, format, source)) {
        noteRejectedType(type);
        return VFW_E_TYPE_NOT_ACCEPTED;
    }
    if (format_.valid && (format_.size.width != format.size.width ||
                          format_.size.height != format.size.height))
        return VFW_E_TYPE_NOT_ACCEPTED;
    format_ = format;
    source_ = source;
    if (source_.num <= 0)
        source_ = Rate{24, 1};
    // 24/30 and their NTSC variants go to 60/59.94; faster sources double so the
    // cadence stays inside the 1..16x range Cadence supports.
    const double fps = double(source_.num) / double(source_.den);
    if (std::abs(fps - 24000.0 / 1001.0) < 0.01 || std::abs(fps - 30000.0 / 1001.0) < 0.01)
        target_ = Rate{60000, 1001};
    else if (fps >= 60)
        target_ = Rate{int(std::lround(fps * 2)), 1};
    else
        target_ = Rate{60, 1};
    if (format_.bytesPerSample > 1) {
        // 10-bit sources are forwarded untouched; the pipeline is 8-bit only.
        pipeline_.reset();
    } else {
        try {
            pipeline_ = std::make_unique<frc::Pipeline>(format_.size, source_, target_,
                                                        Mode::Balanced, radius_, *matcher_);
            pipeline_->setPassthrough(!enabled_);
        } catch (...) {
            return E_FAIL;
        }
    }
    if (!logged_) {
        noteStart(enabled_, backend_, source_, target_, format_.stride, format_.size.width,
                  format_.size.height);
        logged_ = true;
    }
    if (!radiusLogged_) {
        wchar_t line[64]{};
        StringCchPrintfW(line, 64, L"config: balanced radius=%d", radius_);
        noteEvent(line);
        radiusLogged_ = true;
    }
    if (!accepted_)
        accepted_ = cloneType(type);
#ifdef PF_RENDERER_MODE
    if (!wiring_ && accepted_ && !output_->peer()) {
        wiring_ = true;
        if (SUCCEEDED(ensureInner()) && SUCCEEDED(findInnerInput())) {
            const HRESULT wired = output_->connectDownstream(innerIn_, accepted_);
            wchar_t line[200]{};
            StringCchPrintfW(line, 200, L"renderer: inner connect hr=0x%08lX",
                             static_cast<unsigned long>(wired));
            noteEvent(line);
            if (SUCCEEDED(wired))
                ensureDestination();
        }
        wiring_ = false;
    }
#else
    autoWire();
#endif
#ifdef PF_RENDERER_MODE
    if (const char *osd = std::getenv("POLARISFLOW_OSD"); osd && *osd && *osd != '0') {
        wchar_t configured[16]{};
        size_t needed = 0;
        if (_wgetenv_s(&needed, configured, 16, L"POLARISFLOW_OSD_HOTKEY") == 0 && needed)
            wcscpy_s(osdHotkey_, configured);
        osd_ = std::make_unique<pfvr::OsdThread>();
        osdEnabled_ = osd_->start(GetModuleHandleW(nullptr));
        if (osdEnabled_)
            noteEvent(L"osd: overlay thread started");
        else {
            osd_.reset();
            noteEvent(L"osd: overlay thread failed");
        }
    }
#endif
    return S_OK;
}

#ifdef PF_RENDERER_MODE
HRESULT Filter::ensureInner() {
    if (inner_)
        return S_OK;
    // When this DLL is registered under the MPC-VR class id, CoCreateInstance
    // would recreate ourselves; load the real renderer straight from its DLL.
    wchar_t path[MAX_PATH]{};
    DWORD bytes = sizeof(path);
    const wchar_t *override = _wgetenv(L"POLARISFLOW_MPCVR_DLL");
    if (override && *override) {
        wcscpy_s(path, override);
    } else if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\PolarisFlow", L"InnerMpcvr",
                            RRF_RT_REG_SZ, nullptr, path, &bytes) != ERROR_SUCCESS) {
        wcscpy_s(path, L"C:\\Program Files\\Pure Codec\\x64\\MPCVR\\MpcVideoRenderer64.ax");
    }
    HMODULE module = LoadLibraryW(path);
    if (!module) {
        noteEvent(L"renderer: cannot load the MPC Video Renderer DLL");
        return HRESULT_FROM_WIN32(GetLastError());
    }
    using GetClassObject = HRESULT(STDAPICALLTYPE *)(REFCLSID, REFIID, void **);
    const auto getClassObject =
        reinterpret_cast<GetClassObject>(GetProcAddress(module, "DllGetClassObject"));
    HRESULT hr = getClassObject ? S_OK : E_FAIL;
    IClassFactory *factory = nullptr;
    if (SUCCEEDED(hr))
        hr = getClassObject(pfvr::stockId, IID_IClassFactory, reinterpret_cast<void **>(&factory));
    if (SUCCEEDED(hr) && factory) {
        hr = factory->CreateInstance(nullptr, IID_IBaseFilter, reinterpret_cast<void **>(&inner_));
        factory->Release();
    }
    if (FAILED(hr) || !inner_) {
        inner_ = nullptr;
        FreeLibrary(module);
        noteEvent(L"renderer: MPC Video Renderer could not be created");
        return FAILED(hr) ? hr : E_FAIL;
    }
    innerModule_ = module;
    noteEvent(L"renderer: MPC Video Renderer created");
    if (FAILED(inner_->QueryInterface(IID_IBasicVideo,
                                      reinterpret_cast<void **>(&innerBasic_))))
        innerBasic_ = nullptr;
    if (FAILED(inner_->QueryInterface(IID_IVideoWindow,
                                      reinterpret_cast<void **>(&innerWindow_))))
        innerWindow_ = nullptr;
    applyInnerOptions();
    if (std::getenv("POLARISFLOW_FRC_INNER_GRAPH") && graph_) {
        if (SUCCEEDED(graph_->AddFilter(inner_, L"PolarisFlow MPCVR"))) {
            innerInGraph_ = true;
            noteEvent(L"renderer: MPCVR joined the graph");
        }
    }
    // Keep MPC-VR outside the player's graph: presentation works without graph
    // membership, and handing it the graph clock stopped it from showing
    // frames at all. Our own pacing keeps the stream in real time.
    if (graph_)
        inner_->JoinFilterGraph(graph_, L"PolarisFlow MPCVR");
    if (state_ != State_Stopped)
        forwardState(state_);
    return S_OK;
}

void Filter::applyInnerOptions() {
    if (!inner_)
        return;
    char flag[8]{};
    size_t needed = 0;
    if (getenv_s(&needed, flag, sizeof flag, "POLARISFLOW_FRC_LESS_REDRAWS") != 0 || flag[0] != '1')
        return;
    IExFilterConfigLike *config = nullptr;
    if (SUCCEEDED(inner_->QueryInterface(iidExFilterConfig, reinterpret_cast<void **>(&config))) &&
        config) {
        const HRESULT hr = config->Flt_SetBool("lessRedraws", true);
        noteConnect(L"inner lessRedraws", hr);
        config->Release();
    } else {
        noteEvent(L"renderer: inner lessRedraws unavailable");
    }
}

HRESULT Filter::findInnerInput() {
    if (innerIn_)
        return S_OK;
    if (!inner_)
        return E_FAIL;
    IEnumPins *pins = nullptr;
    if (FAILED(inner_->EnumPins(&pins)) || !pins)
        return E_FAIL;
    IPin *pin = nullptr;
    ULONG got = 0;
    while (pins->Next(1, &pin, &got) == S_OK && pin) {
        PIN_DIRECTION direction{};
        pin->QueryDirection(&direction);
        if (direction == PINDIR_INPUT) {
            innerIn_ = pin;
            noteEvent(L"renderer: inner input pin found");
            break;
        }
        pin->Release();
        pin = nullptr;
    }
    pins->Release();
    return innerIn_ ? S_OK : E_FAIL;
}

void Filter::forwardState(FILTER_STATE state) {
    if (innerInGraph_)
        return;
    if (FAILED(ensureInner()))
        return;
    IMediaFilter *media = nullptr;
    if (FAILED(inner_->QueryInterface(IID_IMediaFilter, reinterpret_cast<void **>(&media))) ||
        !media)
        return;
    HRESULT forwarded = E_FAIL;
    switch (state) {
    case State_Stopped: forwarded = media->Stop(); break;
    case State_Paused: forwarded = media->Pause(); break;
    case State_Running: forwarded = media->Run(0); break;
    }
    wchar_t line[128]{};
    StringCchPrintfW(line, 128, L"renderer: inner state=%d hr=0x%08lX",
                     static_cast<int>(state), static_cast<unsigned long>(forwarded));
    noteEvent(line);
    media->Release();
}

// A renderer presents in real time. MPC-VR is not in the player's graph, so
// nothing else blocks the decoder; without this wait the whole chain runs at
// full speed and the video looks fast-forwarded.
void Filter::updateOsd() {
    if (!osdEnabled_ || !osd_)
        return;
    LARGE_INTEGER now{}, frequency{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    const std::int64_t milliseconds =
        frequency.QuadPart ? now.QuadPart * 1000 / frequency.QuadPart : 0;
    const std::int64_t last = osdLastMs_.load();
    if (last && milliseconds - last < 500)
        return;
    osdLastMs_ = milliseconds;

    OAHWND ownerHandle = 0;
    const HWND owner =
        (innerWindow_ && SUCCEEDED(innerWindow_->get_Owner(&ownerHandle)))
            ? reinterpret_cast<HWND>(ownerHandle)
            : nullptr;
    long left = 0, top = 0, width = 0, height = 0;
    const bool haveDestination =
        innerBasic_ &&
        SUCCEEDED(innerBasic_->GetDestinationPosition(&left, &top, &width, &height)) &&
        width > 0 && height > 0;
    const bool usable = owner && IsWindow(owner) && IsWindowVisible(owner) &&
                        !IsIconic(owner) && haveDestination;
    if (!usable) {
        if (osdShown_) {
            osd_->setVisible(false);
            osdShown_ = false;
            pfvr::osdTrace(L"osd: hidden (owner=%p visible=%d iconic=%d dest=%ldx%ld)", owner,
                           owner ? IsWindowVisible(owner) : 0, owner ? IsIconic(owner) : 0, width,
                           height);
        }
        return;
    }
    if (!osdShown_ || owner != osdOwner_ || left != osdDest_.left || top != osdDest_.top ||
        width != osdDest_.right || height != osdDest_.bottom) {
        pfvr::osdTrace(L"osd: owner=%p dest=%ld,%ld %ldx%ld", owner, left, top, width, height);
        osdOwner_ = owner;
        osdDest_ = {left, top, width, height};
    }
    osdShown_ = true;
    pfvr::FrcSnapshotV1 snapshot{};
    snapshot.size = 0;
    Read(&snapshot);
    pfvr::FrcCounters data{};
    counters(data);
    pfvr::OsdText text{};
    pfvr::formatOsd(snapshot, data, pfvr::osdDisplayHz(), text);
    osd_->update(owner, POINT{left, top}, text.lines, true);
}

void Filter::pace(REFERENCE_TIME media, std::uint64_t gen) {
    if (innerInGraph_ || !clock_ || !pacing_.load() || cancelled(gen))
        return;
    // Prefer the graph's own timeline: due = tStart + (media - segment) / rate.
    // Only fall back to the first-arrival anchor when Run/NewSegment never ran.
    const bool scheduled = presentation_.valid();
    REFERENCE_TIME due = 0;
    if (scheduled) {
        due = presentation_.due(media);
    } else {
        if (!hasBase_) {
            clock_->GetTime(&clockBase_);
            mediaBase_ = media;
            hasBase_ = true;
        }
        due = clockBase_ + (media - mediaBase_);
    }
    REFERENCE_TIME began = 0;
    clock_->GetTime(&began);
    auto finish = [&] {
        REFERENCE_TIME now = 0;
        clock_->GetTime(&now);
        trace().add(tracePace, traceId_, media, due, (now - began) / 10000);
        perfAdd(pfvr::frcPerfPaceWait, (now - began) / 10);
        if (scheduled) {
            trace().add(traceLate, traceId_, media, due, (now - due) / 10000);
            const std::int64_t lateUs = (now - due) / 10;
            lateLastUs_ = lateUs;
            auto previous = lateMaxUs_.load();
            while (lateUs > previous &&
                   !lateMaxUs_.compare_exchange_weak(previous, lateUs)) {
            }
            ++lateSamples_;
            if (lateUs > 50000) {
                diagAdd(diagLate, lateUs / 1000);
                diagAnomaly(diagLate);
            }
            {
                std::lock_guard<std::mutex> lock(diagLock_);
                if (diagSegmentOpen_ && lateUs > diagCurrent_.lateMaxUs)
                    diagCurrent_.lateMaxUs = lateUs;
            }
        }
    };
    for (;;) {
        if (!pacing_.load() || state_ != State_Running || cancelled(gen)) {
            finish();
            return;
        }
        REFERENCE_TIME now = 0;
        clock_->GetTime(&now);
        if (now >= due) {
            finish();
            return;
        }
        // A seek or a long stall should not make us sleep through the gap.
        if (due - now > 5000000) {
            if (scheduled) {
                // Clock and graph start disagree by seconds; present now.
                finish();
                return;
            }
            clockBase_ = now;
            mediaBase_ = media;
            finish();
            return;
        }
        DWORD millis = DWORD((due - now) / 10000);
        if (millis > 5)
            millis = 5;
        if (millis == 0)
            millis = 1;
        WaitForSingleObject(wake_, millis);
    }
}

// MPC-VR's DX11 path clears the back buffer and skips the picture while the
// destination rectangle is empty. Players normally set it; when the filter is
// hosted the player may never do so, so fill it in from the owner window.
void Filter::ensureDestination() {
    if (!inner_ || !innerBasic_ || !innerWindow_)
        return;
    OAHWND owner = 0;
    if (FAILED(innerWindow_->get_Owner(&owner)) || !owner)
        return;
    RECT rect{};
    if (!GetClientRect(reinterpret_cast<HWND>(owner), &rect))
        return;
    const long width = rect.right - rect.left;
    const long height = rect.bottom - rect.top;
    if (width <= 0 || height <= 0 || (width == destWidth_ && height == destHeight_))
        return;
    if (FAILED(innerBasic_->SetDestinationPosition(0, 0, width, height)))
        return;
    wchar_t line[160]{};
    StringCchPrintfW(line, 160, L"renderer: destination %ls %ldx%ld",
                     destWidth_ ? L"updated" : L"set", width, height);
    noteEvent(line);
    destWidth_ = width;
    destHeight_ = height;
}
#endif

// Some players connect the decoder to our input and then leave the output
// dangling. With POLARISFLOW_FRC_AUTOWIRE set the filter finishes the job:
// it finds a sink filter (one without output pins) whose input accepts the
// negotiated type and connects to it. The player adds the renderer only after
// our input is connected, so keep trying in the background for a few seconds.
void Filter::autoWire() {
    if (autoWireTried_)
        return;
    autoWireTried_ = true;
    if (!std::getenv("POLARISFLOW_FRC_AUTOWIRE"))
        return;
    tryAutoWireOnce();
    if (output_->peer() || wireWatchStarted_.exchange(true))
        return;
    AddRef();
    std::thread([this] {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        for (int i = 0; i < 60 && !output_->peer(); ++i) {
            Sleep(i == 0 ? 250 : 100);
            tryAutoWireOnce();
        }
        if (SUCCEEDED(com))
            CoUninitialize();
        Release();
    }).detach();
}

bool Filter::tryAutoWireOnce() {
    if (!graph_ || !accepted_ || output_->peer())
        return false;
    noteEvent(L"autowire: looking for a sink filter");
    IEnumFilters *filters = nullptr;
    if (FAILED(graph_->EnumFilters(&filters)) || !filters) {
        noteEvent(L"autowire: EnumFilters failed");
        return false;
    }
    IBaseFilter *candidate = nullptr;
    ULONG gotFilter = 0;
    while (!output_->peer() && filters->Next(1, &candidate, &gotFilter) == S_OK && candidate) {
        if (candidate != static_cast<IBaseFilter *>(this)) {
            bool hasOutput = false;
            IPin *inputs[8]{};
            int count = 0;
            IEnumPins *pins = nullptr;
            if (SUCCEEDED(candidate->EnumPins(&pins)) && pins) {
                IPin *pin = nullptr;
                ULONG gotPin = 0;
                while (pins->Next(1, &pin, &gotPin) == S_OK && pin) {
                    PIN_DIRECTION direction{};
                    pin->QueryDirection(&direction);
                    if (direction == PINDIR_OUTPUT) {
                        hasOutput = true;
                    } else if (count < 8) {
                        inputs[count++] = pin;
                        continue;
                    }
                    pin->Release();
                }
                pins->Release();
            }
            CLSID id{};
            candidate->GetClassID(&id);
            wchar_t line[256]{};
            StringCchPrintfW(line, 256, L"autowire: filter clsid=%08lX sink=%ls inputs=%d",
                             id.Data1, hasOutput ? L"no" : L"yes", count);
            noteEvent(line);
            if (!hasOutput) {
                for (int i = 0; i < count && !output_->peer(); ++i) {
                    IPin *pin = inputs[i];
                    if (SUCCEEDED(pin->QueryAccept(accepted_))) {
                        PIN_INFO pinInfo{};
                        if (SUCCEEDED(pin->QueryPinInfo(&pinInfo))) {
                            StringCchPrintfW(line, 256, L"autowire: trying pin %ls",
                                             pinInfo.achName);
                            noteEvent(line);
                            if (pinInfo.pFilter)
                                pinInfo.pFilter->Release();
                        }
                        IPin *peer = nullptr;
                        if (SUCCEEDED(pin->ConnectedTo(&peer)) && peer) {
                            const HRESULT dropped = pin->Disconnect();
                            StringCchPrintfW(line, 256, L"autowire: disconnect hr=0x%08lX",
                                             static_cast<unsigned long>(dropped));
                            noteEvent(line);
                            peer->Release();
                        }
                        // Renderers may accept the type on QueryAccept but want a
                        // different biSizeImage when the pin really connects.
                        const int width = format_.size.width, height = format_.size.height;
                        const int images[3] = {-1, 0, ((width + 63) & ~63) * height * 3 / 2};
                        for (int attempt = 0; attempt < 3 && !output_->peer(); ++attempt) {
                            AM_MEDIA_TYPE *variant = cloneType(accepted_);
                            if (!variant)
                                break;
                            if (images[attempt] >= 0 && variant->pbFormat &&
                                variant->cbFormat >= sizeof(VIDEOINFOHEADER))
                                reinterpret_cast<VIDEOINFOHEADER *>(variant->pbFormat)
                                    ->bmiHeader.biSizeImage = images[attempt];
                            const HRESULT hr = output_->connectDownstream(pin, variant);
                            StringCchPrintfW(line, 256,
                                             L"autowire: attempt=%d image=%d hr=0x%08lX",
                                             attempt, images[attempt],
                                             static_cast<unsigned long>(hr));
                            noteEvent(line);
                            freeType(variant);
                        }
                    }
                }
            }
            for (int i = 0; i < count; ++i)
                inputs[i]->Release();
        }
        candidate->Release();
    }
    filters->Release();
    noteEvent(output_->peer() ? L"autowire: output connected" : L"autowire: gave up");
    return output_->peer() != nullptr;
}

void Filter::counters(pfvr::FrcCounters &out) const {
    out.framesIn = framesIn_.load();
    out.framesOut = framesOut_.load();
    out.dropped = dropped_.load();
    out.sourceNum = source_.num;
    out.sourceDen = source_.den;
    out.targetNum = target_.num;
    out.targetDen = target_.den;
    out.interpolation = enabled_ ? 1 : 0;
    out.accelerated = backend_ == L"vulkan" ? 1 : 0;
    wcsncpy_s(out.backend, backend_.c_str(), _TRUNCATE);
}

void Filter::logProgress() {
    const auto produced = framesOut_.load();
    if (produced < milestone_)
        return;
    wchar_t line[200]{};
    StringCchPrintfW(line, 200,
                     L"progress: in=%llu out=%llu dropped=%llu interpolation=%ls bits=%d",
                     static_cast<unsigned long long>(framesIn_.load()),
                     static_cast<unsigned long long>(produced),
                     static_cast<unsigned long long>(dropped_.load()),
                     enabled_ ? L"on" : L"off", format_.bits);
    noteEvent(line);
    milestone_ = produced + 240;
}

REFERENCE_TIME Filter::sourceSpan() const {
    return REFERENCE_TIME(10000000.0 * double(source_.den) / double(source_.num) + 0.5);
}

void Filter::resetTimeline() {
    baseTime_ = 0;
    baseKnown_ = false;
    segmentIndex_ = 0;
    lastValidIndex_ = -1;
    lastPts_ = 0;
    lastPtsKnown_ = false;
    pending_.clear();
    firstOutput_ = true;
    gapPending_ = false;
    vfrStrikes_ = 0;
    passthroughSegment_ = false;
    baseDegraded_ = false;
}

void Filter::deliverBatch(std::vector<std::pair<REFERENCE_TIME, Frame>> &outputs,
                          std::uint64_t gen, REFERENCE_TIME span) {
    for (auto &output : outputs) {
        if (cancelled(gen)) {
            ++cancelled_;
            break;
        }
        const bool preroll = output.first < 0;
        const bool discontinuity = firstOutput_ || gapPending_;
        const std::int64_t deliverStart = perfNowUs();
        const SinkResult result = output_->deliver(
            View(output.second.data(), output.second.size()), output.first, output.first + span,
            gen, preroll, discontinuity);
        perfAdd(pfvr::frcPerfDeliver, perfNowUs() - deliverStart);
        // Old-generation deliveries must not touch the new segment's flags or
        // counters after a flush reset.
        if (cancelled(gen)) {
            ++cancelled_;
            break;
        }
        if (result == SinkResult::Delivered || result == SinkResult::Rejected) {
            firstOutput_ = false;
            gapPending_ = false;
        }
        count(result);
        if (result == SinkResult::Rejected || result == SinkResult::Failed)
            break;
    }
    outputs.clear();
}

HRESULT Filter::onSample(IMediaSample *sample) {
    const std::uint64_t gen = generation_.load();
    if (trace().enabled()) {
        REFERENCE_TIME start = 0, stop = 0;
        const HRESULT got = sample->GetTime(&start, &stop);
        int flags = 0;
        if (sample->IsDiscontinuity() == S_OK)
            flags |= 1;
        if (sample->IsPreroll() == S_OK)
            flags |= 2;
        if (sample->IsSyncPoint() == S_OK)
            flags |= 4;
        const long long packed = (sampleIndex_++) | (static_cast<long long>(flags) << 32);
        trace().add(traceSample, traceId_, packed, got, start);
    }
    if (cancelled(gen) || stalled_.load() || !format_.valid)
        return S_FALSE;
#ifdef PF_RENDERER_MODE
    ensureDestination();
#endif
    ++framesIn_;
    {
        std::lock_guard<std::mutex> lock(diagLock_);
        if (!diagSegmentOpen_)
            diagBeginSegmentLocked();
        ++diagCurrent_.framesIn;
    }
    if (passthroughSegment_) {
        const std::int64_t forwardStart = perfNowUs();
        const SinkResult result = output_->forward(sample, gen);
        perfAdd(pfvr::frcPerfDeliver, perfNowUs() - forwardStart);
        count(result);
        logProgress();
        return result == SinkResult::Delivered ? S_OK : S_FALSE;
    }
    if (format_.bytesPerSample > 1) {
        // 10-bit sources pass through untouched: interpolation is 8-bit only.
        if (!tenBitLogged_) {
            tenBitLogged_ = true;
            noteEvent(L"source: 10-bit passthrough (interpolation needs 8-bit)");
        }
        const std::int64_t forwardStart = perfNowUs();
        const SinkResult result = output_->forward(sample, gen);
        perfAdd(pfvr::frcPerfDeliver, perfNowUs() - forwardStart);
        count(result);
        logProgress();
        return result == SinkResult::Delivered ? S_OK : S_FALSE;
    }
    if (!enabled_) {
        // Passthrough keeps the decoder's own sample, timestamps and flags.
        const std::int64_t forwardStart = perfNowUs();
        const SinkResult result = output_->forward(sample, gen);
        perfAdd(pfvr::frcPerfDeliver, perfNowUs() - forwardStart);
        count(result);
        logProgress();
        return result == SinkResult::Delivered ? S_OK : S_FALSE;
    }
    BYTE *data = nullptr;
    if (FAILED(sample->GetPointer(&data)) || !data)
        return E_FAIL;
    if (sample->GetActualDataLength() < long(format_.buffer()))
        return S_FALSE;
    const REFERENCE_TIME span = duration();
    const BYTE *source = data;
    if (format_.padded()) {
        const int w = format_.size.width, h = format_.size.height;
        packed_.resize(std::size_t(format_.packed()));
        for (int y = 0; y < h; ++y)
            std::memcpy(packed_.data() + std::size_t(y) * w,
                        data + std::size_t(y) * format_.stride, w);
        const BYTE *uv = data + std::size_t(format_.stride) * h;
        BYTE *targetUV = packed_.data() + std::size_t(w) * h;
        for (int y = 0; y < h / 2; ++y)
            std::memcpy(targetUV + std::size_t(y) * w,
                        uv + std::size_t(y) * format_.stride, w);
        source = packed_.data();
    }
    std::vector<std::pair<REFERENCE_TIME, Frame>> outputs;
    bool forwardSelf = false;
    {
        // The pipeline must not be reset while it is pushing, but delivery
        // (pacing and Receive) has to happen outside this lock so a flush can
        // unblock the sink without waiting for our stream thread.
        const std::int64_t lockStart = perfNowUs();
        std::lock_guard<std::mutex> lock(pipelineLock_);
        perfAdd(pfvr::frcPerfLockWait, perfNowUs() - lockStart);
        if (cancelled(gen))
            return S_FALSE;
        REFERENCE_TIME pts = 0, ptsStop = 0;
        const bool hasTime = SUCCEEDED(sample->GetTime(&pts, &ptsStop)) && ptsStop >= pts;
        const REFERENCE_TIME period = sourceSpan();
        if (hasTime && lastPtsKnown_) {
            // A large jump or a backwards stamp is a break: never interpolate
            // across it. Repeated small deviations fall back to passthrough.
            const REFERENCE_TIME delta = pts - lastPts_;
            // Account for frames whose timestamp was missing: the expected
            // interval grows with the number of frames since the last valid
            // stamp, so a single missing stamp is not a break.
            const long long skipped = lastValidIndex_ >= 0 ? segmentIndex_ - lastValidIndex_ : 1;
            const REFERENCE_TIME expected = period * (skipped > 0 ? skipped : 1);
            if (delta <= 0 || delta > expected * 3 / 2 || delta < expected / 2) {
                if (pipeline_)
                    pipeline_->reset();
                // Re-anchor on this frame: slots restart at zero.
                segmentIndex_ = 0;
                lastValidIndex_ = -1;
                baseKnown_ = false;
                baseTime_ = 0;
                pending_.clear();
                gapPending_ = true;
                if (++vfrStrikes_ >= 3 && !passthroughSegment_) {
                    passthroughSegment_ = true;
                    forwardSelf = true;
                    noteEvent(L"source: variable frame intervals, passthrough for this segment");
                }
            } else {
                vfrStrikes_ = 0;
            }
        }
        if (hasTime) {
            lastPts_ = pts;
            lastPtsKnown_ = true;
            lastValidIndex_ = segmentIndex_;
        }
        if (!baseKnown_ && hasTime) {
            // Back-calculate the segment base from the first valid stamp so
            // leading frames without timestamps still get the right time.
            baseTime_ = pts - REFERENCE_TIME(double(segmentIndex_) * double(period));
            baseKnown_ = true;
            for (auto &entry : pending_)
                outputs.emplace_back(baseTime_ + entry.first, std::move(entry.second));
            pending_.clear();
        }
        auto emit = [&](const frc::Slot &slot, View frame) {
            if (baseKnown_) {
                outputs.emplace_back(baseTime_ + slot.stamp, Frame(frame.begin(), frame.end()));
            } else if (pending_.size() < 32) {
                pending_.emplace_back(slot.stamp, Frame(frame.begin(), frame.end()));
            } else {
                baseDegraded_ = true;
                baseTime_ = 0;
                baseKnown_ = true;
                noteEvent(L"source: no timestamps, degraded to zero base");
                for (auto &entry : pending_)
                    outputs.emplace_back(entry.first, std::move(entry.second));
                pending_.clear();
                outputs.emplace_back(slot.stamp, Frame(frame.begin(), frame.end()));
            }
        };
        if (!forwardSelf) {
            const std::int64_t generateStart = perfNowUs();
            try {
                if (injectSynthesisFailure_) {
                    injectSynthesisFailure_ = false;
                    throw std::runtime_error("injected synthesis failure");
                }
                pipeline_->push(View(source, std::size_t(format_.packed())), emit);
                perfAdd(pfvr::frcPerfGenerate, perfNowUs() - generateStart);
                algoStats_ = pipeline_->lastStats();
                algoValid_ = true;
                ++segmentIndex_;
            } catch (const std::exception &error) {
                outputs.clear();
                noteSynthesisFailure(widen(error.what()).c_str());
                forwardSelf = true;
            } catch (...) {
                outputs.clear();
                noteSynthesisFailure(L"synthesis failure");
                forwardSelf = true;
            }
        }
    }
    if (forwardSelf) {
        const std::int64_t forwardStart = perfNowUs();
        const SinkResult result = output_->forward(sample, gen);
        perfAdd(pfvr::frcPerfDeliver, perfNowUs() - forwardStart);
        count(result);
        logProgress();
        return result == SinkResult::Delivered ? S_OK : S_FALSE;
    }
    deliverBatch(outputs, gen, span);
    logProgress();
    return cancelled(gen) ? S_FALSE : S_OK;
}

HRESULT Filter::onEndOfStream() {
    trace().add(traceEndOfStream, traceId_);
    diagAdd(diagEndOfStream);
    {
        std::lock_guard<std::mutex> lock(diagLock_);
        diagCloseSegmentLocked(4);
        diagFinalizeLocked(diagNowMs());
    }
    const std::uint64_t gen = generation_.load();
    const REFERENCE_TIME span = duration();
    std::vector<std::pair<REFERENCE_TIME, Frame>> outputs;
    if (pipeline_ && enabled_ && !cancelled(gen) && !stalled_.load() && !passthroughSegment_) {
        {
            std::lock_guard<std::mutex> lock(pipelineLock_);
            if (cancelled(gen))
                return S_OK;
            if (!baseKnown_) {
                baseDegraded_ = true;
                baseTime_ = 0;
                baseKnown_ = true;
                noteEvent(L"source: no timestamps, degraded to zero base");
                for (auto &entry : pending_)
                    outputs.emplace_back(entry.first, std::move(entry.second));
                pending_.clear();
            }
            const std::int64_t generateStart = perfNowUs();
            try {
                pipeline_->end([&](const frc::Slot &slot, View frame) {
                    outputs.emplace_back(baseTime_ + slot.stamp,
                                         Frame(frame.begin(), frame.end()));
                });
                perfAdd(pfvr::frcPerfGenerate, perfNowUs() - generateStart);
                algoStats_ = pipeline_->lastStats();
                algoValid_ = true;
            } catch (const std::exception &error) {
                outputs.clear();
                noteSynthesisFailure(widen(error.what()).c_str());
            } catch (...) {
                outputs.clear();
                noteSynthesisFailure(L"end-of-stream synthesis failure");
            }
        }
        deliverBatch(outputs, gen, span);
    }
    IPin *peer = output_->peer();
    trace().flush();
    if (cancelled(gen) || !peer)
        return S_OK;
    return peer->EndOfStream();
}

void Filter::onFlush(bool begin) {
    trace().add(begin ? traceBeginFlush : traceEndFlush, traceId_);
    diagAdd(begin ? diagFlushBegin : diagFlushEnd);
    if (begin) {
        {
            std::lock_guard<std::mutex> lock(diagLock_);
            diagCloseSegmentLocked(2);
        }
        // Close the entry gate, cancel the old generation and wake anything
        // waiting in pace, then unblock the downstream sink before draining.
        flushing_ = true;
        ++generation_;
        SetEvent(wake_);
        if (output_)
            output_->forwardFlush(true);
        {
            std::lock_guard<std::mutex> lock(pipelineLock_);
            if (pipeline_)
                pipeline_->reset();
            resetTimeline();
#ifdef PF_RENDERER_MODE
            hasBase_ = false;
            presentation_ = {};
#endif
        }
    } else {
        {
            std::lock_guard<std::mutex> lock(pipelineLock_);
            if (pipeline_)
                pipeline_->reset();
            resetTimeline();
        }
        if (output_)
            output_->forwardFlush(false);
        stalled_ = false;
        flushing_ = false;
    }
}

void Filter::onNewSegment(REFERENCE_TIME start, REFERENCE_TIME stop, double rate) {
    trace().add(traceSegment, traceId_, start, stop, static_cast<long long>(rate * 1000.0));
    {
        std::lock_guard<std::mutex> lock(diagLock_);
        diagCloseSegmentLocked(2);
    }
    diagAdd(diagSegmentBegin, static_cast<std::int64_t>(start),
            static_cast<std::int64_t>(rate * 1000.0));
    {
        wchar_t line[128]{};
        StringCchPrintfW(line, 128, L"segment: start=%lld stop=%lld",
                         static_cast<long long>(start), static_cast<long long>(stop));
        noteEvent(line);
    }
    {
        std::lock_guard<std::mutex> lock(pipelineLock_);
        if (pipeline_)
            pipeline_->reset();
        resetTimeline();
    }
#ifdef PF_RENDERER_MODE
    hasBase_ = false;
    presentation_.segment = start;
    presentation_.rate = rate > 0.0 ? rate : 1.0;
#endif
    if (output_)
        output_->forwardNewSegment(start, stop, rate);
}

HRESULT Filter::Stop() {
    trace().add(traceStop, traceId_);
    diagAdd(diagStop);
    channel_.stop();
    pfvr::removeInstance(GetCurrentProcessId(), instanceId_);
    {
        std::lock_guard<std::mutex> lock(diagLock_);
        diagCloseSegmentLocked(8);
        diagFinalizeLocked(diagNowMs());
    }
    flushing_ = true;
    ++generation_;
    SetEvent(wake_);
    state_ = State_Stopped;
    {
        std::lock_guard<std::mutex> lock(pipelineLock_);
        if (pipeline_)
            pipeline_->reset();
        resetTimeline();
#ifdef PF_RENDERER_MODE
        hasBase_ = false;
        presentation_ = {};
        pacing_ = false;
#endif
    }
    if (output_)
        output_->endStream();
#ifdef PF_RENDERER_MODE
    forwardState(State_Stopped);
    if (osd_)
        osd_->setVisible(false);
#endif
    trace().flush();
    return S_OK;
}

HRESULT Filter::Pause() {
    stalled_ = false;
    flushing_ = false;
    state_ = State_Paused;
    if (output_)
        output_->beginStream();
#ifdef PF_RENDERER_MODE
    forwardState(State_Paused);
    pacing_ = false;
#endif
    return S_OK;
}

HRESULT Filter::Run(REFERENCE_TIME tStart) {
    publishInstance();
    startChannel();
    stalled_ = false;
    flushing_ = false;
    trace().add(traceRun, traceId_, tStart);
    state_ = State_Running;
    if (output_)
        output_->beginStream();
#ifdef PF_RENDERER_MODE
    forwardState(State_Running);
    hasBase_ = false;
    presentation_.start = tStart;
    presentation_.known = true;
    pacing_ = true;
#endif
    return S_OK;
}

HRESULT Filter::GetState(DWORD, FILTER_STATE *state) {
    if (!state)
        return E_POINTER;
    *state = state_;
    return S_OK;
}

HRESULT Filter::SetSyncSource(IReferenceClock *clock) {
    if (clock)
        clock->AddRef();
    if (clock_)
        clock_->Release();
    clock_ = clock;
    trace().add(traceClock, traceId_, clock ? 1 : 0);
#ifdef PF_RENDERER_MODE
    presentation_ = {};
#endif
#ifdef PF_RENDERER_MODE
    if (std::getenv("POLARISFLOW_FRC_INNER_CLOCK") && SUCCEEDED(ensureInner())) {
        IMediaFilter *media = nullptr;
        if (SUCCEEDED(inner_->QueryInterface(IID_IMediaFilter,
                                             reinterpret_cast<void **>(&media))) &&
            media) {
            const HRESULT forwarded = media->SetSyncSource(clock);
            wchar_t line[128]{};
            StringCchPrintfW(line, 128, L"renderer: inner clock hr=0x%08lX",
                             static_cast<unsigned long>(forwarded));
            noteEvent(line);
            media->Release();
        }
    }
#endif
#ifdef PF_RENDERER_MODE
#endif
    return S_OK;
}

HRESULT Filter::GetSyncSource(IReferenceClock **clock) {
    if (!clock)
        return E_POINTER;
    *clock = clock_;
    if (clock_)
        clock_->AddRef();
    return S_OK;
}

class PinEnum final : public IEnumPins {
    std::atomic<ULONG> refs_{1};
    Filter *owner_;
    ULONG next_ = 0;
    ~PinEnum() { owner_->Release(); }

  public:
    explicit PinEnum(Filter *owner) : owner_(owner) { owner_->AddRef(); }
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
        if (!left)
            delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE Next(ULONG count, IPin **pins, ULONG *fetched) override {
        if (!pins)
            return E_POINTER;
        ULONG done = 0;
        while (done < count) {
            IPin *pin = owner_->pinAt(int(next_));
            if (!pin)
                break;
            pins[done] = pin;
            pin->AddRef();
            ++done;
            ++next_;
        }
        if (fetched)
            *fetched = done;
        return done == count ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG count) override {
        const ULONG total = ULONG(owner_->pinCount());
        next_ = next_ + count < total ? next_ + count : total;
        return next_ < total || count == 0 ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Reset() override {
        next_ = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(IEnumPins **out) override {
        if (!out)
            return E_POINTER;
        auto *copy = new (std::nothrow) PinEnum(owner_);
        if (!copy)
            return E_OUTOFMEMORY;
        copy->next_ = next_;
        *out = copy;
        return S_OK;
    }
};

HRESULT Filter::EnumPins(IEnumPins **out) {
    noteEvent(L"query: EnumPins");
    if (!out)
        return E_POINTER;
    *out = new (std::nothrow) PinEnum(this);
    return *out ? S_OK : E_OUTOFMEMORY;
}

HRESULT Filter::FindPin(LPCWSTR id, IPin **pin) {
    if (!id || !pin)
        return E_POINTER;
    *pin = nullptr;
    if (!wcscmp(id, pinIn) || !wcscmp(id, L"Input"))
        *pin = input_;
#ifndef PF_RENDERER_MODE
    else if (!wcscmp(id, pinOut) || !wcscmp(id, L"Output"))
        *pin = output_;
#endif
    if (!*pin)
        return VFW_E_NOT_FOUND;
    (*pin)->AddRef();
    return S_OK;
}

HRESULT Filter::QueryFilterInfo(FILTER_INFO *info) {
    if (!info)
        return E_POINTER;
    info->pGraph = graph_;
    if (graph_)
        graph_->AddRef();
    StringCchCopyW(info->achName, 128, filterName);
    return S_OK;
}

HRESULT Filter::JoinFilterGraph(IFilterGraph *graph, LPCWSTR) {
    if (graph)
        graph->AddRef();
    if (graph_)
        graph_->Release();
    graph_ = graph;
#ifdef PF_RENDERER_MODE
    if (inner_)
        inner_->JoinFilterGraph(graph, L"PolarisFlow MPCVR");
#endif
    return S_OK;
}
} // namespace

namespace pfvr {
HRESULT createFilter(REFIID iid, void **out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    Filter *filter = nullptr;
    try {
        filter = new Filter;
    } catch (...) {
        return E_OUTOFMEMORY;
    }
    const HRESULT hr = filter->QueryInterface(iid, out);
    filter->Release();
    return hr;
}

long liveObjects() {
    return live.load();
}

HRESULT createPage(REFIID iid, void **out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    auto *page = new (std::nothrow) Page;
    if (!page)
        return E_OUTOFMEMORY;
    const HRESULT hr = page->QueryInterface(iid, out);
    page->Release();
    return hr;
}
} // namespace pfvr
