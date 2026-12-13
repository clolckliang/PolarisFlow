#pragma once
#include "media.hpp"
#include <atomic>
#include <new>
namespace pfds {
inline std::atomic<long> live{0};
template <class T> class Unknown : public T {
    std::atomic<ULONG> refs{1};

  public:
    Unknown() { ++live; }
    virtual ~Unknown() { --live; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        auto left = --refs;
        if (!left)
            delete this;
        return left;
    }
    HRESULT expose(REFIID id, REFIID supported, void **out) {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (id != IID_IUnknown && id != supported)
            return E_NOINTERFACE;
        *out = static_cast<T *>(this);
        AddRef();
        return S_OK;
    }
};

template <class Interface, class Item> class Enumeration final : public Unknown<Interface> {
    ComPtr<IPin> pins[2];
    Type type;
    ULONG current = 0, total = 0;
    HRESULT get(IPin **out) { return pins[current].CopyTo(out); }
    HRESULT get(AM_MEDIA_TYPE **out) {
        auto mt = static_cast<AM_MEDIA_TYPE *>(CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
        if (!mt)
            return E_OUTOFMEMORY;
        auto hr = duplicate(*mt, type.value);
        if (FAILED(hr)) {
            CoTaskMemFree(mt);
            return hr;
        }
        *out = mt;
        return S_OK;
    }

  public:
    static HRESULT create(Interface **out, IPin *in, IPin *output, const AM_MEDIA_TYPE *t,
                          ULONG index = 0) {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        auto p = new (std::nothrow) Enumeration;
        if (!p)
            return E_OUTOFMEMORY;
        p->current = index;
        if (in) {
            p->pins[0] = in;
            p->pins[1] = output;
            p->total = 2;
        }
        if (t) {
            HRESULT hr = p->type.set(*t);
            if (FAILED(hr)) {
                p->Release();
                return hr;
            }
            p->total = 1;
        }
        *out = p;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
        return this->expose(id, __uuidof(Interface), out);
    }
    HRESULT STDMETHODCALLTYPE Next(ULONG n, Item **out, ULONG *got) override {
        if (got)
            *got = 0;
        if (!out || (!got && n != 1))
            return E_POINTER;
        ULONG i = 0;
        while (i < n && current < total) {
            auto hr = get(out + i);
            if (FAILED(hr))
                return hr;
            ++current;
            ++i;
        }
        if (got)
            *got = i;
        return i == n ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG n) override {
        if (n > total - current) {
            current = total;
            return S_FALSE;
        }
        current += n;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Reset() override {
        current = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(Interface **out) override {
        return create(out, pins[0].Get(), pins[1].Get(), total == 1 ? &type.value : nullptr,
                      current);
    }
};
using Pins = Enumeration<IEnumPins, IPin>;
using Types = Enumeration<IEnumMediaTypes, AM_MEDIA_TYPE>;
} // namespace pfds
