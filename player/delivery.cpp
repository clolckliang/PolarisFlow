#include "filter.hpp"
#ifdef PF_VULKAN
#include "polaris/vulkan.hpp"
#endif
#include <stdexcept>

namespace pfds {
namespace {
HRESULT newLayout(IMediaSample *sample, Format &current) {
    Change change;
    auto hr = sample->GetMediaType(&change.type);
    if (hr != S_OK)
        return hr;
    Format f;
    if (!parse(change.type, f) || !current.samePicture(f))
        return VFW_E_TYPE_NOT_ACCEPTED;
    current = f;
    return S_OK;
}
} // namespace
// Output samples always belong to the negotiated downstream allocator, including bypass.
HRESULT Filter::send(View pixels, const Delivery *d, IMediaSample *original) {
    if (cancelled())
        return S_FALSE;
    ComPtr<IMediaSample> sample;
    HRESULT hr = output.allocator->GetBuffer(sample.GetAddressOf(), nullptr, nullptr, 0);
    if (cancelled())
        return S_FALSE;
    if (hr != S_OK)
        return hr;
    // MPC-VR can attach an aligned layout to the allocator's first sample.
    hr = newLayout(sample.Get(), output.format);
    if (FAILED(hr))
        return hr;
    auto &layout = output.format.surface;
    int bytes = layout.bytes();
    if (sample->GetSize() < bytes)
        return VFW_E_BUFFER_OVERFLOW;
    BYTE *dst = nullptr;
    hr = sample->GetPointer(&dst);
    if (FAILED(hr) || !dst)
        return E_POINTER;
    layout.write(pixels, {dst, std::size_t(bytes)});
    if (FAILED(hr = sample->SetActualDataLength(bytes)))
        return hr;
    REFERENCE_TIME start = 0, stop = 0;
    if (d) {
        start = d->start;
        stop = d->stop;
        hr = sample->SetTime(&start, &stop);
    } else {
        auto time = original->GetTime(&start, &stop);
        if (time == S_OK)
            hr = sample->SetTime(&start, &stop);
        else if (time == VFW_S_NO_STOP_TIME)
            hr = sample->SetTime(&start, nullptr);
        else
            hr = sample->SetTime(nullptr, nullptr);
    }
    if (FAILED(hr))
        return hr;
    if (original && original->GetMediaTime(&start, &stop) == S_OK)
        hr = sample->SetMediaTime(&start, &stop);
    else
        hr = sample->SetMediaTime(nullptr, nullptr);
    if (FAILED(hr))
        return hr;
    if (FAILED(hr = sample->SetPreroll(original && original->IsPreroll() == S_OK)))
        return hr;
    if (FAILED(hr = sample->SetDiscontinuity(d ? d->discontinuity
                                               : original->IsDiscontinuity() == S_OK)))
        return hr;
    if (FAILED(hr = sample->SetSyncPoint(TRUE)))
        return hr;
    if (cancelled())
        return S_FALSE;
    return downstream->Receive(sample.Get());
}
HRESULT Filter::receive(IMediaSample *sample) {
    auto hr = newLayout(sample, input.format);
    if (hr != S_FALSE)
        reset();
    if (FAILED(hr))
        return hr;
    const auto &layout = input.format.surface;
    auto length = sample->GetActualDataLength();
    if (length < layout.bytes() || length > sample->GetSize()) {
        reset();
        return VFW_E_BUFFER_UNDERFLOW;
    }
    BYTE *data = nullptr;
    if (FAILED(sample->GetPointer(&data)) || !data) {
        reset();
        return E_POINTER;
    }
    auto frame = layout.pack({data, std::size_t(length)});
    REFERENCE_TIME start = 0, stop = 0;
    if (!settings.accepts(input.format) || !normalRate || backendFailed ||
        sample->IsPreroll() == S_OK || sample->GetTime(&start, &stop) != S_OK || start < 0 ||
        start > (Tick(1) << 60) || stop <= start || stop - start > 1000000) {
        reset();
        return send(frame, nullptr, sample);
    }
    if (!stream) {
        try {
#ifdef PF_VULKAN
            if (settings.useGpu)
                matcher = make_vulkan();
            else
#endif
                matcher = std::make_unique<CpuMatcher>();
            stream =
                std::make_unique<Stream>(layout.visible, *matcher, settings.mode, settings.target);
        } catch (const std::exception &) {
            backendFailed = true;
            OutputDebugStringW(L"PolarisFlow: backend unavailable, forwarding source samples.\n");
            return send(frame, nullptr, sample);
        }
    }
    HRESULT result = S_OK;
    stream->push(std::move(frame), start, stop, sample->IsDiscontinuity() == S_OK,
                 [&](const Delivery &d) {
                     result = send(d.frame, &d);
                     return result == S_OK;
                 });
    if (stream->failed()) {
        backendFailed = true;
        OutputDebugStringW(L"PolarisFlow: motion pass failed, forwarding source samples.\n");
    }
    return result;
}
HRESULT Pin::Receive(IMediaSample *sample) {
    if (!sample)
        return E_POINTER;
    auto ticket = owner.epoch.load();
    if (owner.flushing)
        return S_FALSE;
    std::lock_guard lock(owner.delivery);
    if (ticket != owner.epoch || owner.flushing || owner.ended)
        return S_FALSE;
    if (owner.state == State_Stopped)
        return VFW_E_WRONG_STATE;
    if (!owner.downstream)
        return VFW_E_NOT_CONNECTED;
    try {
        return owner.receive(sample);
    } catch (const std::bad_alloc &) {
        owner.reset();
        return E_OUTOFMEMORY;
    } catch (...) {
        owner.reset();
        return E_FAIL;
    }
}
HRESULT Pin::ReceiveMultiple(IMediaSample **samples, long count, long *processed) {
    if (!samples || !processed)
        return E_POINTER;
    *processed = 0;
    if (count < 0)
        return E_INVALIDARG;
    for (; *processed < count; ++*processed) {
        auto hr = Receive(samples[*processed]);
        if (hr != S_OK)
            return hr;
    }
    return S_OK;
}
HRESULT Pin::BeginFlush() {
    if (!input)
        return E_UNEXPECTED;
    owner.flushing = true;
    ++owner.epoch;
    // Unblock an outstanding GetBuffer/Receive before taking the streaming lock.
    HRESULT hr = owner.output.peer ? owner.output.peer->BeginFlush() : S_OK;
    std::lock_guard lock(owner.delivery);
    owner.reset();
    return hr;
}
HRESULT Pin::EndFlush() {
    if (!input)
        return E_UNEXPECTED;
    std::lock_guard lock(owner.delivery);
    owner.reset();
    auto hr = owner.output.peer ? owner.output.peer->EndFlush() : S_OK;
    if (SUCCEEDED(hr))
        owner.flushing = false;
    return hr;
}
HRESULT Pin::NewSegment(REFERENCE_TIME start, REFERENCE_TIME stop, double rate) {
    if (!input)
        return E_UNEXPECTED;
    std::lock_guard lock(owner.delivery);
    ++owner.epoch;
    owner.reset();
    owner.normalRate = rate == 1.0;
    return owner.output.peer ? owner.output.peer->NewSegment(start, stop, rate)
                             : VFW_E_NOT_CONNECTED;
}
HRESULT Pin::EndOfStream() {
    if (!input)
        return E_UNEXPECTED;
    std::lock_guard lock(owner.delivery);
    if (owner.cancelled() || owner.ended)
        return S_FALSE;
    if (!owner.output.peer)
        return VFW_E_NOT_CONNECTED;
    if (owner.stream) {
        HRESULT result = S_OK;
        try {
            owner.stream->finish([&](const Delivery &d) {
                result = owner.send(d.frame, &d);
                return result == S_OK;
            });
        } catch (...) {
            owner.reset();
            return E_FAIL;
        }
        if (result != S_OK)
            return result;
    }
    if (owner.cancelled())
        return S_FALSE;
    owner.ended = true;
    return owner.output.peer->EndOfStream();
}
} // namespace pfds
