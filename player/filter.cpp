#include "filter.hpp"
#include <algorithm>
#include <cwchar>
#include <strsafe.h>
namespace pfds {
namespace {
bool flag(const wchar_t *key, const wchar_t *expected) {
    wchar_t value[32]{};
    auto len = GetEnvironmentVariableW(key, value, 32);
    return len && len < 32 && !lstrcmpiW(value, expected);
}
HRESULT systemAllocator(IMemAllocator **p) {
    return CoCreateInstance(CLSID_MemoryAllocator, nullptr, CLSCTX_INPROC_SERVER, IID_IMemAllocator,
                            reinterpret_cast<void **>(p));
}
} // namespace
Settings::Settings() {
    if (flag(L"POLARISFLOW_MODE", L"blend")) {
        enabled = true;
        mode = Mode::Blend;
    }
    if (flag(L"POLARISFLOW_MODE", L"balanced")) {
        enabled = true;
        mode = Mode::Balanced;
    }
    if (flag(L"POLARISFLOW_MODE", L"pyramid")) {
        enabled = true;
        mode = Mode::Pyramid;
    }
    if (flag(L"POLARISFLOW_TARGET", L"59.94"))
        target = {60000, 1001};
#ifdef PF_VULKAN
    useGpu = mode != Mode::Blend && !flag(L"POLARISFLOW_BACKEND", L"cpu");
#endif
}
Filter::Filter() {
    StringCchCopyW(name, MAX_FILTER_NAME, title);
}
HRESULT Filter::QueryInterface(REFIID id, void **out) {
    return expose(id == IID_IMediaFilter || id == IID_IPersist ? IID_IBaseFilter : id,
                  IID_IBaseFilter, out);
}
HRESULT Filter::GetClassID(CLSID *id) {
    if (!id)
        return E_POINTER;
    *id = filterId;
    return S_OK;
}
HRESULT Filter::GetState(DWORD, FILTER_STATE *out) {
    if (!out)
        return E_POINTER;
    *out = state.load();
    return S_OK;
}
HRESULT Filter::SetSyncSource(IReferenceClock *p) {
    std::lock_guard lock(control);
    clock = p;
    return S_OK;
}
HRESULT Filter::GetSyncSource(IReferenceClock **p) {
    if (!p)
        return E_POINTER;
    std::lock_guard lock(control);
    return clock.CopyTo(p);
}
HRESULT Filter::EnumPins(IEnumPins **out) {
    return Pins::create(out, &input, &output, nullptr);
}
HRESULT Filter::FindPin(LPCWSTR id, IPin **out) {
    if (!id || !out)
        return E_POINTER;
    *out = nullptr;
    for (auto p : {&input, &output})
        if (!lstrcmpW(id, p->id())) {
            *out = p;
            AddRef();
            return S_OK;
        }
    return VFW_E_NOT_FOUND;
}
HRESULT Filter::QueryFilterInfo(FILTER_INFO *out) {
    if (!out)
        return E_POINTER;
    std::lock_guard lock(control);
    StringCchCopyW(out->achName, MAX_FILTER_NAME, name);
    out->pGraph = graph;
    if (graph)
        graph->AddRef();
    return S_OK;
}
HRESULT Filter::JoinFilterGraph(IFilterGraph *next, LPCWSTR label) {
    std::lock_guard lock(control);
    graph = next;
    StringCchCopyW(name, MAX_FILTER_NAME, label ? label : title);
    return S_OK;
}
HRESULT Filter::activate(FILTER_STATE next) {
    std::lock_guard lock(control);
    if (state == State_Stopped) {
        if (!input.peer || !output.peer || !output.allocator)
            return VFW_E_NOT_CONNECTED;
        auto hr = output.allocator->Commit();
        if (FAILED(hr))
            return hr;
        normalRate = true;
        flushing = false;
    }
    state = next;
    return S_OK;
}
HRESULT Filter::Stop() {
    state = State_Stopped;
    ++epoch;
    auto hr = output.allocator ? output.allocator->Decommit() : S_OK;
    std::lock_guard lock(delivery);
    reset();
    stream.reset();
    matcher.reset();
    backendFailed = false;
    return hr;
}

ULONG Pin::AddRef() {
    return owner.AddRef();
}
ULONG Pin::Release() {
    return owner.Release();
}
HRESULT Pin::QueryInterface(REFIID iid, void **out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (iid == IID_IUnknown || iid == IID_IPin)
        *out = static_cast<IPin *>(this);
    else if (input && iid == IID_IMemInputPin)
        *out = static_cast<IMemInputPin *>(this);
    else if (!input && (iid == IID_IMediaSeeking || iid == IID_IMediaPosition)) {
        std::lock_guard lock(owner.control);
        if (!seeking) {
            ComPtr<IUnknown> inner;
            HRESULT hr = CoCreateInstance(CLSID_SeekingPassThru, static_cast<IPin *>(this),
                                          CLSCTX_INPROC_SERVER, IID_IUnknown,
                                          reinterpret_cast<void **>(inner.GetAddressOf()));
            if (FAILED(hr))
                return hr;
            ComPtr<ISeekingPassThru> init;
            hr = inner->QueryInterface(IID_ISeekingPassThru,
                                       reinterpret_cast<void **>(init.GetAddressOf()));
            if (FAILED(hr))
                return hr;
            hr = init->Init(FALSE, &owner.input);
            if (FAILED(hr))
                return hr;
            seeking = inner;
        }
        return seeking->QueryInterface(iid, out);
    } else
        return E_NOINTERFACE;
    AddRef();
    return S_OK;
}
HRESULT Pin::QueryDirection(PIN_DIRECTION *dir) {
    if (!dir)
        return E_POINTER;
    *dir = input ? PINDIR_INPUT : PINDIR_OUTPUT;
    return S_OK;
}
HRESULT Pin::QueryPinInfo(PIN_INFO *info) {
    if (!info)
        return E_POINTER;
    info->pFilter = &owner;
    owner.AddRef();
    QueryDirection(&info->dir);
    StringCchCopyW(info->achName, MAX_PIN_NAME, id());
    return S_OK;
}
HRESULT Pin::QueryId(LPWSTR *out) {
    if (!out)
        return E_POINTER;
    auto n = std::wcslen(id()) + 1;
    *out = static_cast<LPWSTR>(CoTaskMemAlloc(n * sizeof(wchar_t)));
    if (!*out)
        return E_OUTOFMEMORY;
    return StringCchCopyW(*out, n, id());
}
HRESULT Pin::ConnectedTo(IPin **out) {
    if (!out)
        return E_POINTER;
    std::lock_guard lock(owner.control);
    *out = nullptr;
    return peer ? peer.CopyTo(out) : VFW_E_NOT_CONNECTED;
}
HRESULT Pin::ConnectionMediaType(AM_MEDIA_TYPE *out) {
    if (!out)
        return E_POINTER;
    std::lock_guard lock(owner.control);
    *out = {};
    return peer ? duplicate(*out, type.value) : VFW_E_NOT_CONNECTED;
}
HRESULT Pin::Disconnect() {
    std::lock_guard lock(owner.control);
    if (owner.state != State_Stopped)
        return VFW_E_NOT_STOPPED;
    if (!peer)
        return S_FALSE;
    peer.Reset();
    allocator.Reset();
    if (!input)
        owner.downstream.Reset();
    clearType(type.value);
    return S_OK;
}
HRESULT Pin::QueryAccept(const AM_MEDIA_TYPE *t) {
    Format f;
    if (!parse(t, f))
        return S_FALSE;
    std::lock_guard lock(owner.control);
    if (!owner.input.peer)
        return input ? S_OK : S_FALSE;
    return f.samePicture(owner.input.format) ? S_OK : S_FALSE;
}
HRESULT Filter::propose(Type &mt) {
    if (!input.peer)
        return VFW_E_NOT_CONNECTED;
    auto hr = mt.set(input.type.value);
    if (SUCCEEDED(hr) && settings.accepts(input.format))
        setDuration(mt.value, settings.duration());
    return hr;
}
HRESULT Pin::EnumMediaTypes(IEnumMediaTypes **out) {
    std::lock_guard lock(owner.control);
    if (peer)
        return Types::create(out, nullptr, nullptr, &type.value);
    if (input || !owner.input.peer)
        return Types::create(out, nullptr, nullptr, nullptr);
    Type proposed;
    auto hr = owner.propose(proposed);
    return FAILED(hr) ? hr : Types::create(out, nullptr, nullptr, &proposed.value);
}
HRESULT Pin::ReceiveConnection(IPin *p, const AM_MEDIA_TYPE *t) {
    if (!p || !t)
        return E_POINTER;
    if (!input)
        return VFW_E_INVALID_DIRECTION;
    std::lock_guard lock(owner.control);
    if (owner.state != State_Stopped)
        return VFW_E_NOT_STOPPED;
    if (peer)
        return VFW_E_ALREADY_CONNECTED;
    PIN_DIRECTION dir;
    if (FAILED(p->QueryDirection(&dir)) || dir != PINDIR_OUTPUT)
        return VFW_E_INVALID_DIRECTION;
    Format parsed;
    if (!parse(t, parsed) || (owner.output.peer && !parsed.samePicture(owner.output.format)))
        return VFW_E_TYPE_NOT_ACCEPTED;
    auto hr = type.set(*t);
    if (FAILED(hr))
        return hr;
    format = parsed;
    peer = p;
    return S_OK;
}
HRESULT Pin::Connect(IPin *p, const AM_MEDIA_TYPE *request) {
    if (!p)
        return E_POINTER;
    if (input)
        return VFW_E_INVALID_DIRECTION;
    std::lock_guard lock(owner.control);
    if (owner.state != State_Stopped)
        return VFW_E_NOT_STOPPED;
    if (peer)
        return VFW_E_ALREADY_CONNECTED;
    Type proposed;
    HRESULT hr = owner.propose(proposed);
    if (FAILED(hr))
        return hr;
    if (request) {
        if ((request->majortype != GUID_NULL && request->majortype != MEDIATYPE_Video) ||
            (request->subtype != GUID_NULL && request->subtype != nv12) ||
            (request->formattype != GUID_NULL && request->formattype != proposed.value.formattype))
            return VFW_E_TYPE_NOT_ACCEPTED;
        if (request->cbFormat) {
            if (QueryAccept(request) != S_OK)
                return VFW_E_TYPE_NOT_ACCEPTED;
            hr = proposed.set(*request);
            if (FAILED(hr))
                return hr;
            if (owner.settings.accepts(owner.input.format))
                setDuration(proposed.value, owner.settings.duration());
        }
    }
    return owner.negotiate(p, proposed.value);
}
HRESULT Filter::negotiate(IPin *p, const AM_MEDIA_TYPE &mt) {
    ComPtr<IMemInputPin> sink;
    HRESULT hr =
        p->QueryInterface(IID_IMemInputPin, reinterpret_cast<void **>(sink.GetAddressOf()));
    if (FAILED(hr))
        return hr;
    if (!parse(&mt, output.format))
        return VFW_E_TYPE_NOT_ACCEPTED;
    hr = output.type.set(mt);
    if (FAILED(hr))
        return hr;
    // Some renderers query their upstream peer during ReceiveConnection.
    output.peer = p;
    hr = p->ReceiveConnection(&output, &mt);
    if (hr != S_OK) {
        output.Disconnect();
        return FAILED(hr) ? hr : VFW_E_TYPE_NOT_ACCEPTED;
    }
    auto fail = [&](HRESULT error) {
        p->Disconnect();
        output.Disconnect();
        return error;
    };
    ALLOCATOR_PROPERTIES req{}, actual{};
    if (FAILED(sink->GetAllocatorRequirements(&req)))
        req = {};
    req.cBuffers = std::max<LONG>(3, req.cBuffers);
    req.cbBuffer = std::max<LONG>(output.format.surface.bytes(), req.cbBuffer);
    req.cbAlign = std::max<LONG>(1, req.cbAlign);
    auto &alloc = output.allocator;
    if (FAILED(sink->GetAllocator(alloc.GetAddressOf())) || !alloc) {
        hr = systemAllocator(alloc.ReleaseAndGetAddressOf());
        if (FAILED(hr))
            return fail(hr);
    }
    hr = alloc->SetProperties(&req, &actual);
    if (FAILED(hr))
        return fail(hr);
    if (actual.cbBuffer < output.format.surface.bytes() || actual.cBuffers < 1)
        return fail(VFW_E_BADALIGN);
    hr = sink->NotifyAllocator(alloc.Get(), FALSE);
    if (FAILED(hr))
        return fail(hr);
    downstream = sink;
    return S_OK;
}
HRESULT Pin::GetAllocator(IMemAllocator **out) {
    if (!out)
        return E_POINTER;
    std::lock_guard lock(owner.control);
    *out = nullptr;
    if (!allocator) {
        auto hr = systemAllocator(allocator.GetAddressOf());
        if (FAILED(hr))
            return hr;
    }
    return allocator.CopyTo(out);
}
HRESULT Pin::GetAllocatorRequirements(ALLOCATOR_PROPERTIES *req) {
    if (!req)
        return E_POINTER;
    *req = {1, 1, 1, 0};
    return S_OK;
}
HRESULT Pin::NotifyAllocator(IMemAllocator *p, BOOL) {
    if (!p)
        return E_POINTER;
    std::lock_guard lock(owner.control);
    allocator = p;
    return S_OK;
}
} // namespace pfds
