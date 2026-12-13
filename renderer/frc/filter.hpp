#pragma once
#include <cstdint>
#include <dshow.h>

namespace pfvr {
// Snapshot shown by the property page and returned by IFrcStatus.
struct FrcCounters {
    std::uint64_t framesIn = 0;
    std::uint64_t framesOut = 0;
    std::uint64_t dropped = 0;
    int sourceNum = 0, sourceDen = 1;
    int targetNum = 0, targetDen = 1;
    int interpolation = 0; // 1 when POLARISFLOW_FRC=1 enabled synthesis
    int accelerated = 0;   // 1 when the Vulkan backend is in use
    wchar_t backend[96] = L"cpu";
};

inline constexpr GUID frcStatusId = {
    0x8d51c2a4, 0x0b7f, 0x4e63, {0x9a, 0x0c, 0x37, 0x52, 0x6f, 0xb1, 0x28, 0xc4}};
struct IFrcStatus : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Read(FrcCounters *out) = 0;
};

// Versioned snapshot for the OSD/diagnostics work. The legacy IFrcStatus ABI
// above stays untouched; this interface is additive and always reports the
// units and which fields are actually measured.
enum FrcSnapshotValid : std::uint32_t {
    frcValidCounters = 1u << 0,
    frcValidPath = 1u << 1,
    frcValidRates = 1u << 2,
    frcValidLate = 1u << 3,
    frcValidRenderer = 1u << 4,
    frcValidAudioVideo = 1u << 5, // production playback cannot measure this
    frcValidBackend = 1u << 6,
};
enum FrcPath : std::uint32_t {
    frcPathUnknown = 0,
    frcPathPassthrough = 1,
    frcPathInterpolated = 2,
    frcPathTenBitPassthrough = 3,
};
// All times are microseconds unless the field says otherwise. Unknown fields
// are covered by frcValid* bits so the UI can print "-" instead of zero.
struct FrcSnapshotV1 {
    std::uint32_t size = sizeof(FrcSnapshotV1);
    std::uint32_t version = 2;
    std::uint32_t valid = 0;
    std::uint32_t path = frcPathUnknown;
    std::uint32_t bits = 0;
    std::uint32_t reserved0 = 0;
    std::uint64_t sampleQpc100ns = 0;
    std::uint64_t framesIn = 0;
    std::uint64_t framesOut = 0;
    std::uint64_t rejected = 0;
    std::uint64_t failed = 0;
    std::uint64_t cancelled = 0;
    std::uint64_t framesDrawn = 0;
    std::uint64_t framesDroppedInRenderer = 0;
    std::int64_t jitterMs = 0;
    std::int64_t syncOffsetMs = 0;
    std::int64_t lateLastUs = 0;
    std::int64_t lateMaxUs = 0;
    std::uint64_t lateSamples = 0;
    std::int64_t audioVideoUs = 0;
    std::uint32_t sourceNum = 0, sourceDen = 1;
    std::uint32_t targetNum = 0, targetDen = 1;
    std::uint32_t reserved[6] = {};
    std::uint32_t width = 0, height = 0, stride = 0;
    std::uint32_t radius = 0;
    std::uint32_t displayHz = 0; // 0 = unknown / not measured by the filter
    wchar_t backend[32] = L"";
};
inline constexpr GUID frcSnapshotId = {
    0x5e2b8d31, 0x7a44, 0x4c19, {0x9f, 0x62, 0x18, 0xd4, 0x7b, 0x03, 0xa6, 0x51}};
struct IFrcSnapshot : IUnknown {
    // Set size/version in the buffer; Read fills at most size bytes.
    virtual HRESULT STDMETHODCALLTYPE Read(FrcSnapshotV1 *out) = 0;
};

// OSD-03 diagnostics: per-segment timeline and bounded anomaly records.
// Export methods return text only; the caller writes the file and decides
// where it goes. No media path, title or pixel data is ever included.
struct FrcSegmentV1 {
    std::uint32_t size = sizeof(FrcSegmentV1);
    std::uint32_t version = 1;
    std::uint64_t startQpcMs = 0;
    std::uint64_t endQpcMs = 0; // 0 while the segment is still open
    std::int64_t segmentStart100ns = 0;
    double rate = 1.0;
    std::uint64_t framesIn = 0, framesOut = 0;
    std::uint64_t rejected = 0, failed = 0, cancelled = 0;
    std::int64_t lateMaxUs = 0;
    std::uint32_t path = 0;
    std::uint32_t bits = 0;
    std::uint32_t flags = 0; // 1 = opened, 2 = closed by flush, 4 = eos, 8 = stop
};
inline constexpr GUID frcDiagId = {
    0x7c93a2d5, 0x4b18, 0x4f77, {0x8d, 0x31, 0x6a, 0x2e, 0xc4, 0x59, 0x10, 0x83}};
struct FrcRecordInfoV1 {
    std::uint32_t size = sizeof(FrcRecordInfoV1);
    std::uint32_t version = 1;
    std::uint32_t reason = 0;
    std::uint32_t events = 0;
    std::uint64_t t0Ms = 0, t1Ms = 0;
};
struct IFrcDiag : IUnknown {
    // Copy up to capacity segments; count = written, total = available.
    virtual HRESULT STDMETHODCALLTYPE GetTimeline(FrcSegmentV1 *segments, std::uint32_t capacity,
                                                  std::uint32_t *count,
                                                  std::uint32_t *total) = 0;
    // format 0 = JSON, 1 = CSV. Buffer may be null to query the required size.
    virtual HRESULT STDMETHODCALLTYPE GetTimelineText(std::uint32_t format, wchar_t *buffer,
                                                      std::uint32_t chars,
                                                      std::uint32_t *required) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRecordCount(std::uint32_t *count) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRecordInfo(std::uint32_t index,
                                                    FrcRecordInfoV1 *info) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRecordText(std::uint32_t index, std::uint32_t format,
                                                    wchar_t *buffer, std::uint32_t chars,
                                                    std::uint32_t *required) = 0;
    // Normalized, replayable text: offsets relative to the record start plus
    // segment parameters. No paths, titles or media content.
    virtual HRESULT STDMETHODCALLTYPE GetRecordReplayText(std::uint32_t index, wchar_t *buffer,
                                                          std::uint32_t chars,
                                                          std::uint32_t *required) = 0;
    // Manual mark: captures roughly the previous/next five seconds of events.
    virtual HRESULT STDMETHODCALLTYPE MarkNow() = 0;
};

// OSD-04 performance page. Stage indexes are stable; unsupported stages keep
// valid=0 so the UI prints "-" instead of zero.
enum FrcPerfStage : std::uint32_t {
    frcPerfLockWait = 0,
    frcPerfGenerate,
    frcPerfDeliver,
    frcPerfPaceWait,
    frcPerfUpload,
    frcPerfSearch,
    frcPerfReadback,
    frcPerfSynthesis,
    frcPerfPresent,
    frcPerfStageCount,
};
struct FrcPerfStageV1 {
    std::int64_t lastUs = 0;
    std::int64_t avgUs = 0;
    std::int64_t p95Us = 0;
    std::int64_t maxUs = 0;
    std::uint32_t cpu = 0; // 1 = CPU work, 0 = waiting/GPU/downstream
    std::uint32_t samples = 0;
    std::uint32_t valid = 0;
};
struct FrcPerfSnapshotV1 {
    std::uint32_t size = sizeof(FrcPerfSnapshotV1);
    std::uint32_t version = 1;
    std::uint64_t qpcMs = 0;
    std::uint64_t frameBytes = 0;
    std::uint64_t bufferedFrames = 0;
    std::uint64_t estimatedBytes = 0;
    std::uint32_t memoryValid = 0;
    std::uint32_t reserved = 0;
    FrcPerfStageV1 stages[frcPerfStageCount]{};
};
inline constexpr GUID frcPerfId = {
    0x4b2f9a61, 0x8c37, 0x4d0e, {0x9a, 0x74, 0x3e, 0xb1, 0x52, 0x88, 0x6d, 0x05}};
struct IFrcPerf : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Read(FrcPerfSnapshotV1 *out) = 0;
};

// OSD-05 algorithm page: last estimated pair, read-only.
struct FrcAlgoSnapshotV1 {
    std::uint32_t size = sizeof(FrcAlgoSnapshotV1);
    std::uint32_t version = 1;
    std::uint32_t valid = 0; // 1 phase, 2 motion, 4 residual, 8 confidence,
                             // 16 cut, 32 frozen ROI (unsupported today)
    std::uint32_t cut = 0;
    std::uint32_t same = 0;
    std::uint32_t frozen = 0;
    std::int32_t blocks = 0;
    double phase = 0.0;
    double meanX = 0.0, meanY = 0.0;
    double residual = 0.0;
    double confidence = 0.0;
};
inline constexpr GUID frcAlgoId = {
    0x2a7d5c94, 0x63e1, 0x4b82, {0xb5, 0x08, 0x4f, 0xd2, 0x91, 0x3c, 0x77, 0x6e}};
struct IFrcAlgo : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Read(FrcAlgoSnapshotV1 *out) = 0;
};

// CP-01 control plane. Values are deliberately small and versioned; the
// environment remains an explicit override and the active source is reported.
enum FrcControlSource : std::uint32_t {
    frcSourceDefault = 0,
    frcSourceSaved = 1,
    frcSourceEnvironment = 2,
    frcSourceControl = 3,
};
struct FrcConfigV1 {
    std::uint32_t size = sizeof(FrcConfigV1);
    std::uint32_t version = 1;
    std::uint64_t instanceId = 0;
    std::uint32_t expectedRevision = 0;
    std::uint32_t enabled = 0;
    std::uint32_t mode = 0; // 0 balanced, 1 pyramid
    std::uint32_t radius = 4;
    std::uint32_t gpu = 0;
    std::uint32_t reserved[4] = {};
};
struct FrcValidationV1 {
    std::uint32_t size = sizeof(FrcValidationV1);
    std::uint32_t version = 1;
    std::uint32_t ok = 0;
    std::uint32_t requiresReconnect = 0;
    std::uint32_t revision = 0;
    std::uint32_t reserved = 0;
    wchar_t reason[96] = L"";
};
struct FrcActiveV1 {
    std::uint32_t size = sizeof(FrcActiveV1);
    std::uint32_t version = 1;
    std::uint32_t revision = 0;
    std::uint32_t source = 0;
    FrcConfigV1 config{};
};
struct FrcParamRangeV1 {
    wchar_t id[32] = L"";
    std::uint32_t type = 0; // 0 bool, 1 int
    std::int32_t minimum = 0, maximum = 0, step = 0, defaultValue = 0;
    wchar_t unit[16] = L"";
};
struct FrcStageDescriptorV1 {
    std::uint32_t size = sizeof(FrcStageDescriptorV1);
    std::uint32_t version = 1;
    wchar_t stageId[32] = L"";
    std::uint32_t algorithmVersion = 1;
    wchar_t backend[32] = L"";
    std::uint32_t inputFormat = 0; // 0 NV12, 1 P010
    std::uint32_t outputFormat = 0;
    std::uint32_t bitDepth = 8;
    std::uint32_t multiplierNum = 0, multiplierDen = 1;
    std::uint32_t historyFrames = 1;
    std::uint64_t memoryLimitBytes = 0;
    std::uint32_t paramCount = 0;
    FrcParamRangeV1 params[4]{};
    wchar_t fallbackId[32] = L"passthrough";
};
struct FrcApplyV1 {
    std::uint32_t size = sizeof(FrcApplyV1);
    std::uint32_t version = 1;
    std::uint32_t ok = 0;
    std::uint32_t requiresReconnect = 0;
    std::uint32_t revision = 0;
    std::uint32_t reserved = 0;
    wchar_t reason[96] = L"";
};
inline constexpr GUID frcControlId = {
    0x6d4a1f73, 0x2b95, 0x4c08, {0xa7, 0x3e, 0x51, 0xd8, 0x9b, 0x62, 0x0f, 0x47}};
struct FrcHealthV1 {
    std::uint32_t size = sizeof(FrcHealthV1);
    std::uint32_t version = 1;
    std::uint32_t fallbackActive = 0;
    std::uint32_t synthesisFailures = 0;
    std::uint64_t lastFailureQpcMs = 0;
    wchar_t reason[96] = L"";
    std::uint32_t reserved[4] = {};
};
struct FrcOsdStateV1 {
    std::uint32_t size = sizeof(FrcOsdStateV1);
    std::uint32_t version = 1;
    std::uint32_t enabled = 0;
    std::uint32_t visible = 0;
    wchar_t hotkey[16] = L"F2";
};
struct IFrcControl : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetCapabilities(FrcStageDescriptorV1 *stages,
                                                      std::uint32_t capacity,
                                                      std::uint32_t *count,
                                                      std::uint32_t *total) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetActive(FrcActiveV1 *out) = 0;
    virtual HRESULT STDMETHODCALLTYPE Validate(const FrcConfigV1 *config,
                                               FrcValidationV1 *result) = 0;
    virtual HRESULT STDMETHODCALLTYPE BeginPreview(const FrcConfigV1 *config,
                                                   FrcValidationV1 *result,
                                                   std::uint32_t *previewId) = 0;
    virtual HRESULT STDMETHODCALLTYPE Apply(std::uint32_t previewId,
                                            FrcApplyV1 *result) = 0;
    virtual HRESULT STDMETHODCALLTYPE Cancel(std::uint32_t previewId) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetHealth(FrcHealthV1 *out) = 0;
    // Persist a config that needs a reconnect without touching the active
    // pipeline; it is picked up on the next launch.
    virtual HRESULT STDMETHODCALLTYPE SaveForNextLaunch(const FrcConfigV1 *config,
                                                        FrcApplyV1 *result) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetOsdState(FrcOsdStateV1 *out) = 0;
};

// Creates the frame interpolation filter. The caller owns the returned reference.
HRESULT createFilter(REFIID iid, void **out);
// Creates the read-only property page. The caller owns the returned reference.
HRESULT createPage(REFIID iid, void **out);
// Number of filter and pin objects still alive; used by DllCanUnloadNow.
long liveObjects();
} // namespace pfvr
