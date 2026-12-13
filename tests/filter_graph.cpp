// Graph-free checks for the frame interpolation filter.
// Covers the schedule, the streaming pipeline and the COM surface; no GPU or player.
#include "frc/filter.hpp"
#include "frc/pipeline.hpp"
#include "ids.hpp"
#include "polaris/flow.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dshow.h>
#include <vector>

using namespace polaris;

namespace {
void require(bool ok, const char *what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        std::exit(1);
    }
}

Frame make(Size s, int seed) {
    Frame frame(s.bytes());
    for (int y = 0; y < s.height; ++y)
        for (int x = 0; x < s.width; ++x)
            frame[y * s.width + x] =
                Byte((x * 3 + y * 5 + seed * 17 + (x / 8) * (y / 8)) & 0xff);
    for (std::size_t i = std::size_t(s.pixels()); i < frame.size(); ++i)
        frame[i] = Byte(128 + ((i + seed) & 15));
    return frame;
}

bool equal(const Frame &a, const Frame &b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size()) == 0;
}

struct Recorded {
    std::vector<frc::Slot> slots;
    std::vector<Frame> frames;
};

Recorded feed(Size s, Rate source, Rate target, int count, bool passthrough = false) {
    CpuMatcher matcher;
    frc::Pipeline pipeline(s, source, target, Mode::Balanced, 4, matcher);
    pipeline.setPassthrough(passthrough);
    Recorded out;
    auto sink = [&](const frc::Slot &slot, View frame) {
        out.slots.push_back(slot);
        out.frames.emplace_back(frame.begin(), frame.end());
    };
    for (int i = 0; i < count; ++i) {
        const Frame frame = make(s, i);
        pipeline.push(frame, sink);
    }
    pipeline.end(sink);
    return out;
}

void cadence24to60() {
    const Size s{320, 180};
    const auto out = feed(s, {24, 1}, {60, 1}, 24);
    require(out.slots.size() == 60, "24 -> 60 emits 60 frames");
    require(out.slots.front().stamp == 0, "first stamp is zero");
    for (std::size_t i = 1; i < out.slots.size(); ++i) {
        require(out.slots[i].stamp > out.slots[i - 1].stamp, "stamps increase");
        const auto step = out.slots[i].stamp - out.slots[i - 1].stamp;
        require(step == 166666 || step == 166667, "stamp spacing is 1/60 s");
    }
    for (std::size_t i = 0; i < out.slots.size(); ++i) {
        if (out.slots[i].phase == 0.0 && !out.slots[i].tail) {
            const auto source = make(s, int(out.slots[i].left));
            if (!equal(out.frames[i], source)) {
                std::fprintf(stderr,
                             "slot %zu left %llu phase %f: out=%u,%u,%u source=%u,%u,%u\n", i,
                             static_cast<unsigned long long>(out.slots[i].left),
                             out.slots[i].phase, out.frames[i][0], out.frames[i][1],
                             out.frames[i][2], source[0], source[1], source[2]);
                std::exit(1);
            }
        }
    }
}

void cadenceFractional() {
    const Size s{320, 180};
    const auto out = feed(s, {24000, 1001}, {60000, 1001}, 24);
    require(out.slots.size() == 60, "23.976 -> 59.94 emits 60 frames");
    for (std::size_t i = 1; i < out.slots.size(); ++i) {
        const auto step = out.slots[i].stamp - out.slots[i - 1].stamp;
        require(step == 166833 || step == 166834, "stamp spacing is 1001/60000 s");
    }
}

void cadence30to60() {
    const Size s{320, 180};
    const auto out = feed(s, {30, 1}, {60, 1}, 30);
    require(out.slots.size() == 60, "30 -> 60 emits 60 frames");
    require(std::abs(out.slots[1].phase - 0.5) < 1e-9, "30 -> 60 midpoint phase");
    require(std::abs(out.slots[2].phase) < 1e-9, "30 -> 60 returns to a source frame");
}

void resetDropsStream() {
    const Size s{160, 90};
    CpuMatcher matcher;
    frc::Pipeline pipeline(s, {24, 1}, {60, 1}, Mode::Balanced, 4, matcher);
    int count = 0;
    auto sink = [&](const frc::Slot &, View) { ++count; };
    for (int i = 0; i < 5; ++i)
        pipeline.push(make(s, i), sink);
    pipeline.reset();
    count = 0;
    for (int i = 0; i < 24; ++i)
        pipeline.push(make(s, i), sink);
    pipeline.end(sink);
    require(count == 60, "reset drops the previous stream");
}

void tailHoldsLastFrame() {
    const Size s{160, 90};
    const auto out = feed(s, {24, 1}, {60, 1}, 3);
    require(out.slots.size() == 8, "three frames produce the tail hold");
    int tails = 0;
    for (const auto &slot : out.slots)
        tails += slot.tail ? 1 : 0;
    require(tails == 2, "two tail slots hold the last frame");
    for (std::size_t i = out.slots.size() - 2; i < out.slots.size(); ++i)
        require(equal(out.frames[i], make(s, 2)), "tail repeats the last source frame");
}

void passthroughCopiesFrames() {
    const Size s{160, 90};
    const auto out = feed(s, {24, 1}, {60, 1}, 5, true);
    require(out.slots.size() == 5, "passthrough emits one frame per input");
    for (std::size_t i = 0; i < out.slots.size(); ++i)
        require(equal(out.frames[i], make(s, int(i))), "passthrough copies the input frame");
    require(out.slots[1].stamp == 416667, "passthrough keeps source timestamps");
}

void filterSurface() {
    require(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "COM initialization");
    IBaseFilter *filter = nullptr;
    require(SUCCEEDED(pfvr::createFilter(IID_IBaseFilter, reinterpret_cast<void **>(&filter))),
            "create filter");
    CLSID cls{};
    require(SUCCEEDED(filter->GetClassID(&cls)) && cls == pfvr::frcId, "class id");

    IEnumPins *pins = nullptr;
    require(SUCCEEDED(filter->EnumPins(&pins)), "enumerate pins");
    IPin *input = nullptr, *output = nullptr;
    ULONG fetched = 0;
    require(pins->Next(1, &input, &fetched) == S_OK && fetched == 1, "input pin");
    PIN_DIRECTION dir{};
    require(SUCCEEDED(input->QueryDirection(&dir)) && dir == PINDIR_INPUT, "input direction");
    require(pins->Next(1, &output, &fetched) == S_OK && fetched == 1, "output pin");
    require(SUCCEEDED(output->QueryDirection(&dir)) && dir == PINDIR_OUTPUT, "output direction");

    IPin *found = nullptr;
    require(SUCCEEDED(filter->FindPin(L"Output", &found)) && found == output,
            "find pin by name");
    found->Release();

    VIDEOINFOHEADER header{};
    header.bmiHeader.biWidth = 320;
    header.bmiHeader.biHeight = 180;
    header.bmiHeader.biSizeImage = 320 * 180 * 3 / 2;
    header.AvgTimePerFrame = 416667;
    AM_MEDIA_TYPE type{};
    type.majortype = MEDIATYPE_Video;
    type.subtype = MEDIASUBTYPE_NV12;
    type.formattype = FORMAT_VideoInfo;
    type.pbFormat = reinterpret_cast<BYTE *>(&header);
    type.cbFormat = sizeof(header);
    require(output->QueryAccept(&type) == S_OK, "NV12 accepted");
    header.bmiHeader.biSizeImage = 0;
    require(output->QueryAccept(&type) == S_OK, "NV12 without an explicit image size");
    type.subtype = MEDIASUBTYPE_RGB32;
    require(output->QueryAccept(&type) == S_FALSE, "RGB32 rejected");

    ISpecifyPropertyPages *pages = nullptr;
    require(SUCCEEDED(filter->QueryInterface(IID_ISpecifyPropertyPages,
                                             reinterpret_cast<void **>(&pages))),
            "property pages");
    CAUUID list{};
    require(SUCCEEDED(pages->GetPages(&list)) && list.cElems == 1 &&
                list.pElems[0] == pfvr::frcPageId,
            "page id");
    CoTaskMemFree(list.pElems);
    pages->Release();

    IPropertyPage *page = nullptr;
    require(SUCCEEDED(pfvr::createPage(IID_IPropertyPage, reinterpret_cast<void **>(&page))),
            "create page");
    PROPPAGEINFO pageInfo{};
    require(SUCCEEDED(page->GetPageInfo(&pageInfo)) && pageInfo.pszTitle &&
                wcscmp(pageInfo.pszTitle, L"PolarisFlow FRC") == 0,
            "page title");
    CoTaskMemFree(pageInfo.pszTitle);
    page->Release();

    pfvr::IFrcStatus *status = nullptr;
    require(SUCCEEDED(filter->QueryInterface(pfvr::frcStatusId,
                                             reinterpret_cast<void **>(&status))),
            "status interface");
    pfvr::FrcCounters counters{};
    require(SUCCEEDED(status->Read(&counters)), "read counters");
    require(counters.interpolation == 0, "interpolation is off by default");
    require(counters.sourceNum > 0 && counters.targetNum == 60, "rates are reported");
    require(wcslen(counters.backend) > 0, "backend is reported");
    status->Release();

    output->Release();
    input->Release();
    pins->Release();
    filter->Release();
    require(pfvr::liveObjects() == 0, "all filter objects released");
    CoUninitialize();
}

// Loads the built .ax the way a player would and creates the filter from its exports.
void dllSurface(const char *path) {
    HMODULE module = LoadLibraryA(path);
    require(module != nullptr, "load PolarisFlowFRC.ax");
    auto getClass = reinterpret_cast<HRESULT(WINAPI *)(REFCLSID, REFIID, void **)>(
        GetProcAddress(module, "DllGetClassObject"));
    auto canUnload = reinterpret_cast<HRESULT(WINAPI *)()>(GetProcAddress(module, "DllCanUnloadNow"));
    require(getClass && canUnload, "filter exports");
    IClassFactory *factory = nullptr;
    require(SUCCEEDED(getClass(pfvr::pageId, IID_IClassFactory,
                                reinterpret_cast<void **>(&factory))) == false,
            "unknown class is rejected");
    require(SUCCEEDED(getClass(pfvr::frcId, IID_IClassFactory, reinterpret_cast<void **>(&factory))),
            "filter class factory");
    IBaseFilter *filter = nullptr;
    require(SUCCEEDED(factory->CreateInstance(nullptr, IID_IBaseFilter,
                                              reinterpret_cast<void **>(&filter))),
            "create filter from the DLL");
    CLSID cls{};
    require(SUCCEEDED(filter->GetClassID(&cls)) && cls == pfvr::frcId, "DLL class id");
    filter->Release();
    factory->Release();
    require(canUnload() == S_OK, "DLL unloads when idle");
    FreeLibrary(module);
}
} // namespace

int main(int argc, char **argv) {
    // These checks describe the default state; do not inherit the user's switch.
    _putenv_s("POLARISFLOW_FRC", "");
    _putenv_s("POLARISFLOW_FRC_GPU", "0");
    cadence24to60();
    cadenceFractional();
    cadence30to60();
    resetDropsStream();
    tailHoldsLastFrame();
    passthroughCopiesFrames();
    filterSurface();
    if (argc > 1)
        dllSurface(argv[1]);
    std::puts("pass");
    return 0;
}
