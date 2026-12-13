#pragma once
#include "enum.hpp"
#include <memory>
#include <mutex>
namespace pfds {
class Filter;
class Pin final : public IPin, public IMemInputPin {
    Filter &owner;
    const bool input;
    friend class Filter;
    ComPtr<IPin> peer;
    ComPtr<IUnknown> seeking;
    ComPtr<IMemAllocator> allocator;
    Type type;
    Format format;
    const wchar_t *id() const { return input ? L"Input" : L"Output"; }

  public:
    Pin(Filter &filter, bool in) : owner(filter), input(in) {}
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **) override;
    HRESULT STDMETHODCALLTYPE Connect(IPin *, const AM_MEDIA_TYPE *) override;
    HRESULT STDMETHODCALLTYPE ReceiveConnection(IPin *, const AM_MEDIA_TYPE *) override;
    HRESULT STDMETHODCALLTYPE Disconnect() override;
    HRESULT STDMETHODCALLTYPE ConnectedTo(IPin **) override;
    HRESULT STDMETHODCALLTYPE ConnectionMediaType(AM_MEDIA_TYPE *) override;
    HRESULT STDMETHODCALLTYPE QueryPinInfo(PIN_INFO *) override;
    HRESULT STDMETHODCALLTYPE QueryDirection(PIN_DIRECTION *) override;
    HRESULT STDMETHODCALLTYPE QueryId(LPWSTR *) override;
    HRESULT STDMETHODCALLTYPE QueryAccept(const AM_MEDIA_TYPE *) override;
    HRESULT STDMETHODCALLTYPE EnumMediaTypes(IEnumMediaTypes **) override;
    HRESULT STDMETHODCALLTYPE QueryInternalConnections(IPin **, ULONG *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE EndOfStream() override;
    HRESULT STDMETHODCALLTYPE BeginFlush() override;
    HRESULT STDMETHODCALLTYPE EndFlush() override;
    HRESULT STDMETHODCALLTYPE NewSegment(REFERENCE_TIME, REFERENCE_TIME, double) override;
    HRESULT STDMETHODCALLTYPE GetAllocator(IMemAllocator **) override;
    HRESULT STDMETHODCALLTYPE NotifyAllocator(IMemAllocator *, BOOL) override;
    HRESULT STDMETHODCALLTYPE GetAllocatorRequirements(ALLOCATOR_PROPERTIES *) override;
    HRESULT STDMETHODCALLTYPE Receive(IMediaSample *) override;
    HRESULT STDMETHODCALLTYPE ReceiveMultiple(IMediaSample **, long, long *) override;
    HRESULT STDMETHODCALLTYPE ReceiveCanBlock() override { return S_OK; }
};

struct Settings {
    Mode mode = Mode::Balanced;
    Rate target{60, 1};
    bool enabled = false, useGpu = false;
    Settings();
    bool accepts(const Format &f) const {
        return enabled && (f.duration == 0 || (f.duration >= 250000 && f.duration <= 1000000));
    }
    Tick duration() const { return (10000000LL * target.den + target.num / 2) / target.num; }
};
class Filter final : public Unknown<IBaseFilter> {
    friend class Pin;
    std::recursive_mutex control;
    std::mutex delivery;
    std::atomic<FILTER_STATE> state{State_Stopped};
    std::atomic<bool> flushing{false};
    std::atomic<unsigned> epoch{0};
    IFilterGraph *graph = nullptr; // weak reference per IBaseFilter::JoinFilterGraph
    wchar_t name[MAX_FILTER_NAME]{};
    ComPtr<IReferenceClock> clock;
    Pin input{*this, true}, output{*this, false};
    ComPtr<IMemInputPin> downstream;
    Settings settings;
    std::unique_ptr<Matcher> matcher;
    std::unique_ptr<Stream> stream;
    bool normalRate = true, ended = false, backendFailed = false;
    HRESULT activate(FILTER_STATE);
    HRESULT propose(Type &);
    HRESULT negotiate(IPin *, const AM_MEDIA_TYPE &);
    HRESULT receive(IMediaSample *);
    HRESULT send(View, const Delivery *, IMediaSample *original = nullptr);
    bool cancelled() const { return flushing || state == State_Stopped; }
    void reset() {
        if (stream)
            stream->reset();
        ended = false;
    }

  public:
    Filter();
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **) override;
    HRESULT STDMETHODCALLTYPE GetClassID(CLSID *) override;
    HRESULT STDMETHODCALLTYPE Stop() override;
    HRESULT STDMETHODCALLTYPE Pause() override { return activate(State_Paused); }
    HRESULT STDMETHODCALLTYPE Run(REFERENCE_TIME) override { return activate(State_Running); }
    HRESULT STDMETHODCALLTYPE GetState(DWORD, FILTER_STATE *) override;
    HRESULT STDMETHODCALLTYPE SetSyncSource(IReferenceClock *) override;
    HRESULT STDMETHODCALLTYPE GetSyncSource(IReferenceClock **) override;
    HRESULT STDMETHODCALLTYPE EnumPins(IEnumPins **) override;
    HRESULT STDMETHODCALLTYPE FindPin(LPCWSTR, IPin **) override;
    HRESULT STDMETHODCALLTYPE QueryFilterInfo(FILTER_INFO *) override;
    HRESULT STDMETHODCALLTYPE JoinFilterGraph(IFilterGraph *, LPCWSTR) override;
    HRESULT STDMETHODCALLTYPE QueryVendorInfo(LPWSTR *) override { return E_NOTIMPL; }
};
} // namespace pfds
