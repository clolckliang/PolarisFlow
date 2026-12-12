#define COBJMACROS
#define INITGUID
#include <d3d11.h>
#include <stdio.h>
#include <windows.h>
static FILE *out;
static unsigned queries, advertised, created;
static void error(const char *op, HRESULT hr) {
    fprintf(out, "  %s failed HRESULT=0x%08lX\n", op, (unsigned long)hr);
}
static void scan(ID3D11VideoDevice *v, UINT w, UINT h, DXGI_RATIONAL in, DXGI_RATIONAL target) {
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc = {
        D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, in, w, h, target, w, h,
        D3D11_VIDEO_USAGE_PLAYBACK_NORMAL};
    ID3D11VideoProcessorEnumerator *e = NULL;
    fprintf(out, " %ux%u %u/%u -> %u/%u\n", w, h, in.Numerator, in.Denominator, target.Numerator,
            target.Denominator);
    HRESULT hr = ID3D11VideoDevice_CreateVideoProcessorEnumerator(v, &desc, &e);
    if (FAILED(hr)) {
        error("enumerator", hr);
        return;
    }
    D3D11_VIDEO_PROCESSOR_CAPS c = {0};
    hr = ID3D11VideoProcessorEnumerator_GetVideoProcessorCaps(e, &c);
    if (FAILED(hr)) {
        error("caps", hr);
        goto done;
    }
    ++queries;
    fprintf(out, "  modes=%u filters=0x%X features=0x%X\n", c.RateConversionCapsCount, c.FilterCaps,
            c.FeatureCaps);
    DXGI_FORMAT fmt[] = {DXGI_FORMAT_NV12, DXGI_FORMAT_P010, DXGI_FORMAT_B8G8R8A8_UNORM};
    const char *name[] = {"NV12", "P010", "BGRA8"};
    for (int f = 0; f < 3; f++) {
        UINT flags = 0;
        hr = ID3D11VideoProcessorEnumerator_CheckVideoProcessorFormat(e, fmt[f], &flags);
        if (FAILED(hr))
            error(name[f], hr);
        else
            fprintf(out, "  %s input=%d output=%d\n", name[f], !!(flags & 1), !!(flags & 2));
    }
    for (UINT i = 0; i < c.RateConversionCapsCount; i++) {
        D3D11_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS r = {0};
        hr = ID3D11VideoProcessorEnumerator_GetVideoProcessorRateConversionCaps(e, i, &r);
        if (FAILED(hr)) {
            error("rate caps", hr);
            continue;
        }
        int frc = !!(r.ProcessorCaps & D3D11_VIDEO_PROCESSOR_PROCESSOR_CAPS_FRAME_RATE_CONVERSION);
        advertised += frc;
        fprintf(out, "  mode=%u FRC=%d past=%u future=%u flags=0x%X custom=%u\n", i, frc,
                r.PastFrames, r.FutureFrames, r.ProcessorCaps, r.CustomRateCount);
        for (UINT j = 0; j < r.CustomRateCount; j++) {
            D3D11_VIDEO_PROCESSOR_CUSTOM_RATE a = {0};
            hr = ID3D11VideoProcessorEnumerator_GetVideoProcessorCustomRate(e, i, j, &a);
            if (FAILED(hr))
                error("custom rate", hr);
            else
                fprintf(out, "   custom=%u/%u inFramesOrFields=%u outFrames=%u interlaced=%d\n",
                        a.CustomRate.Numerator, a.CustomRate.Denominator, a.InputFramesOrFields,
                        a.OutputFrames, a.InputInterlaced);
        }
        ID3D11VideoProcessor *p = NULL;
        hr = ID3D11VideoDevice_CreateVideoProcessor(v, e, i, &p);
        if (FAILED(hr))
            error("create", hr);
        else {
            fprintf(out, "   create=OK\n");
            created += frc;
            ID3D11VideoProcessor_Release(p);
        }
    }
done:
    ID3D11VideoProcessorEnumerator_Release(e);
}
static void test(IDXGIAdapter1 *a) {
    ID3D11Device *d = NULL;
    HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)a, D3D_DRIVER_TYPE_UNKNOWN, NULL,
                                   D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0, D3D11_SDK_VERSION,
                                   &d, NULL, NULL);
    if (FAILED(hr)) {
        error("VIDEO_SUPPORT, retry without flag", hr);
        hr = D3D11CreateDevice((IDXGIAdapter *)a, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, NULL, 0,
                               D3D11_SDK_VERSION, &d, NULL, NULL);
        if (FAILED(hr)) {
            error("D3D11CreateDevice", hr);
            return;
        }
    }
    ID3D11VideoDevice *v = NULL;
    hr = ID3D11Device_QueryInterface(d, &IID_ID3D11VideoDevice, (void **)&v);
    if (FAILED(hr))
        error("ID3D11VideoDevice", hr);
    else {
        static const UINT rates[][4] = {{24000, 1001, 60000, 1001},
                                        {24, 1, 48, 1},
                                        {24, 1, 60, 1},
                                        {24, 1, 96, 1},
                                        {24, 1, 120, 1},
                                        {25, 1, 60, 1},
                                        {30, 1, 60, 1},
                                        {30, 1, 120, 1},
                                        {60, 1, 120, 1}};
        static const UINT sizes[][2] = {{1280, 720}, {1920, 1080}, {3840, 2160}};
        queries = advertised = created = 0;
        for (unsigned k = 0; k < sizeof sizes / sizeof sizes[0]; k++)
            for (unsigned j = 0; j < sizeof rates / sizeof rates[0]; j++) {
                const UINT *r = rates[j];
                DXGI_RATIONAL x = {r[0], r[1]}, y = {r[2], r[3]};
                scan(v, sizes[k][0], sizes[k][1], x, y);
            }
        fprintf(out, "SUMMARY profiles=%u FRC_mode_entries=%u FRC_created=%u\n", queries,
                advertised, created);
        ID3D11VideoDevice_Release(v);
    }
    ID3D11Device_Release(d);
}
int main(void) {
    out = stdout;
    puts("Polaris Video Probe 1.0 | D3D11 capabilities only");
    IDXGIFactory1 *f = NULL;
    HRESULT hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f);
    if (FAILED(hr)) {
        error("factory", hr);
        return 1;
    }
    for (UINT n = 0;; n++) {
        IDXGIAdapter1 *a = NULL;
        hr = IDXGIFactory1_EnumAdapters1(f, n, &a);
        if (hr == DXGI_ERROR_NOT_FOUND)
            break;
        if (FAILED(hr)) {
            error("adapter", hr);
            break;
        }
        DXGI_ADAPTER_DESC1 d = {0};
        hr = IDXGIAdapter1_GetDesc1(a, &d);
        if (FAILED(hr))
            error("desc", hr);
        else if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            char label[512] = {0};
            WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, label, sizeof label, NULL, NULL);
            printf("\nGPU %u %s PCI=%04X:%04X\n", n, label, d.VendorId, d.DeviceId);
            test(a);
        }
        IDXGIAdapter1_Release(a);
    }
    IDXGIFactory1_Release(f);
    return 0;
}
