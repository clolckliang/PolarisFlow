#pragma once
#include "polaris/stream.hpp"
#include <windows.h>

#include <cstring>
#include <dshow.h>
#include <dvdmedia.h>
#include <wrl/client.h>

namespace pfds {
using Microsoft::WRL::ComPtr;
using namespace polaris;
inline constexpr GUID filterId = {
    0xddb275eb, 0x0efc, 0x4b63, {0x89, 0x32, 0x5a, 0xa8, 0x0d, 0xde, 0x15, 0xc1}};
inline constexpr wchar_t title[] = L"PolarisFlow FRC (NV12)";
inline constexpr GUID nv12 = {0x3231564e, 0, 0x10, {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};

inline void clearType(AM_MEDIA_TYPE &t) {
    CoTaskMemFree(t.pbFormat);
    if (t.pUnk)
        t.pUnk->Release();
    t = {};
}
inline HRESULT duplicate(AM_MEDIA_TYPE &out, const AM_MEDIA_TYPE &t) {
    out = {};
    if (t.cbFormat) {
        if (!t.pbFormat || t.cbFormat > 1024 * 1024)
            return E_INVALIDARG;
        auto bytes = static_cast<BYTE *>(CoTaskMemAlloc(t.cbFormat));
        if (!bytes)
            return E_OUTOFMEMORY;
        std::memcpy(bytes, t.pbFormat, t.cbFormat);
        out = t;
        out.pbFormat = bytes;
    } else {
        out = t;
        out.pbFormat = nullptr;
    }
    if (out.pUnk)
        out.pUnk->AddRef();
    return S_OK;
}
struct Type {
    AM_MEDIA_TYPE value{};
    Type() = default;
    Type(const Type &) = delete;
    ~Type() { clearType(value); }
    HRESULT set(const AM_MEDIA_TYPE &t) {
        AM_MEDIA_TYPE temp{};
        auto hr = duplicate(temp, t);
        if (SUCCEEDED(hr)) {
            clearType(value);
            value = temp;
        }
        return hr;
    }
};
struct Change {
    AM_MEDIA_TYPE *type = nullptr;
    ~Change() {
        if (type) {
            clearType(*type);
            CoTaskMemFree(type);
        }
    }
};

struct Format {
    Surface surface{};
    Tick duration = 0;
    bool samePicture(const Format &other) const {
        return surface.visible.width == other.surface.visible.width &&
               surface.visible.height == other.surface.visible.height;
    }
};
inline bool parse(const AM_MEDIA_TYPE *mt, Format &result) {
    if (!mt || !mt->pbFormat || mt->majortype != MEDIATYPE_Video || mt->subtype != nv12 ||
        mt->bTemporalCompression || mt->cbFormat > 1024 * 1024)
        return false;
    BITMAPINFOHEADER bitmap{};
    RECT crop{};
    Tick duration;
    if (mt->formattype == FORMAT_VideoInfo2 && mt->cbFormat >= sizeof(VIDEOINFOHEADER2)) {
        VIDEOINFOHEADER2 header;
        std::memcpy(&header, mt->pbFormat, sizeof(header));
        if (header.dwInterlaceFlags & AMINTERLACE_IsInterlaced)
            return false;
        bitmap = header.bmiHeader;
        crop = header.rcSource;
        duration = header.AvgTimePerFrame;
    } else if (mt->formattype == FORMAT_VideoInfo && mt->cbFormat >= sizeof(VIDEOINFOHEADER)) {
        VIDEOINFOHEADER header;
        std::memcpy(&header, mt->pbFormat, sizeof(header));
        bitmap = header.bmiHeader;
        crop = header.rcSource;
        duration = header.AvgTimePerFrame;
    } else
        return false;
    if (bitmap.biSize < sizeof(bitmap) || bitmap.biCompression != nv12.Data1 ||
        bitmap.biBitCount != 12 || crop.left != 0 || crop.top != 0 ||
        (crop.right == 0) != (crop.bottom == 0))
        return false;
    int w = crop.right ? crop.right : bitmap.biWidth;
    int h = crop.bottom ? crop.bottom : bitmap.biHeight;
    if (w < 2 || h < 2 || w > 3840 || h > 2160 || (w | h) & 1 || bitmap.biWidth < w ||
        bitmap.biHeight < h || bitmap.biWidth > 8192 || bitmap.biHeight > 4320 ||
        (bitmap.biWidth | bitmap.biHeight) & 1)
        return false;
    result = {{{w, h}, bitmap.biWidth, bitmap.biHeight}, duration};
    if (bitmap.biSizeImage && bitmap.biSizeImage != DWORD(bitmap.biWidth * bitmap.biHeight * 3 / 2))
        return false;
    return true;
}
inline void setDuration(AM_MEDIA_TYPE &mt, Tick duration) {
    // Both VIDEOINFOHEADERs have the same prefix through AvgTimePerFrame.
    static_assert(offsetof(VIDEOINFOHEADER, AvgTimePerFrame) ==
                  offsetof(VIDEOINFOHEADER2, AvgTimePerFrame));
    std::memcpy(mt.pbFormat + offsetof(VIDEOINFOHEADER, AvgTimePerFrame), &duration,
                sizeof(duration));
}
} // namespace pfds
