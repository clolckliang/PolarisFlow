#pragma once
#include "frc/filter.hpp"

#include <cstdio>
#include <cwchar>
#include <string>

namespace pfvr {
// CP-02 page model: B is a draft of the active config, validation and apply go
// through IFrcControl, and per-parameter locks keep A/B edits explicit.
class PageDraft {
  public:
    enum Lock : std::uint32_t {
        lockEnabled = 1u << 0,
        lockMode = 1u << 1,
        lockRadius = 1u << 2,
        lockGpu = 1u << 3,
    };

    bool Load(IFrcControl *control) {
        control_ = control;
        if (!control_)
            return false;
        active_ = {};
        active_.size = sizeof(active_);
        if (FAILED(control_->GetActive(&active_)))
            return false;
        draft_ = active_.config;
        stage_ = {};
        stage_.size = sizeof(stage_);
        std::uint32_t count = 0, total = 0;
        control_->GetCapabilities(&stage_, 1, &count, &total);
        validation_ = {};
        result_ = {};
        wcscpy_s(status_, L"ready");
        return true;
    }

    const FrcActiveV1 &active() const { return active_; }
    const FrcConfigV1 &draft() const { return draft_; }
    const FrcStageDescriptorV1 &capabilities() const { return stage_; }
    const FrcValidationV1 &validation() const { return validation_; }
    const FrcApplyV1 &result() const { return result_; }
    const wchar_t *status() const { return status_; }
    bool dirty() const {
        return draft_.enabled != active_.config.enabled || draft_.mode != active_.config.mode ||
               draft_.radius != active_.config.radius || draft_.gpu != active_.config.gpu;
    }
    bool locked(std::uint32_t lock) const { return (locks_ & lock) != 0; }
    void setLock(std::uint32_t lock, bool on) {
        locks_ = on ? (locks_ | lock) : (locks_ & ~lock);
    }
    bool setEnabled(bool value) {
        if (locked(lockEnabled))
            return false;
        draft_.enabled = value ? 1 : 0;
        return true;
    }
    bool setMode(std::uint32_t value) {
        if (locked(lockMode))
            return false;
        draft_.mode = value;
        return true;
    }
    bool setRadius(std::uint32_t value) {
        if (locked(lockRadius))
            return false;
        draft_.radius = value;
        return true;
    }
    bool setGpu(bool value) {
        if (locked(lockGpu))
            return false;
        draft_.gpu = value ? 1 : 0;
        return true;
    }

    bool Validate() {
        if (!control_)
            return false;
        FrcConfigV1 config = draft_;
        config.size = sizeof(config);
        config.instanceId = active_.config.instanceId;
        config.expectedRevision = active_.revision;
        validation_ = {};
        validation_.size = sizeof(validation_);
        if (FAILED(control_->Validate(&config, &validation_))) {
            wcscpy_s(status_, L"validation call failed");
            return false;
        }
        if (validation_.reason[0])
            wcsncpy_s(status_, validation_.reason, _TRUNCATE);
        else
            wcscpy_s(status_, validation_.ok ? L"valid" : L"invalid");
        return validation_.ok != 0;
    }

    bool Apply() {
        if (!Validate())
            return false;
        if (validation_.requiresReconnect) {
            wcscpy_s(status_, L"apply needs a reconnect");
            return false;
        }
        FrcConfigV1 config = draft_;
        config.size = sizeof(config);
        config.instanceId = active_.config.instanceId;
        config.expectedRevision = active_.revision;
        FrcValidationV1 previewValidation{};
        previewValidation.size = sizeof(previewValidation);
        std::uint32_t preview = 0;
        if (FAILED(control_->BeginPreview(&config, &previewValidation, &preview)) || !preview) {
            wcsncpy_s(status_, previewValidation.reason, _TRUNCATE);
            return false;
        }
        result_ = {};
        result_.size = sizeof(result_);
        if (FAILED(control_->Apply(preview, &result_)) || !result_.ok) {
            wcsncpy_s(status_, result_.reason[0] ? result_.reason : L"apply failed", _TRUNCATE);
            return false;
        }
        active_ = {};
        active_.size = sizeof(active_);
        control_->GetActive(&active_);
        draft_ = active_.config;
        wcscpy_s(status_, L"applied");
        return true;
    }

    void Cancel() {
        draft_ = active_.config;
        validation_ = {};
        result_ = {};
        wcscpy_s(status_, L"cancelled");
    }

    // For a change that needs a reconnect: persist it without touching the
    // active pipeline. Returns true when the saved config was written.
    bool SaveDeferred() {
        if (!Validate())
            return false;
        if (!validation_.requiresReconnect) {
            wcscpy_s(status_, L"change can be applied without a restart");
            return false;
        }
        FrcConfigV1 config = draft_;
        config.size = sizeof(config);
        config.instanceId = active_.config.instanceId;
        config.expectedRevision = active_.revision;
        result_ = {};
        result_.size = sizeof(result_);
        if (FAILED(control_->SaveForNextLaunch(&config, &result_)) || !result_.ok) {
            wcsncpy_s(status_, result_.reason[0] ? result_.reason : L"deferred save failed",
                      _TRUNCATE);
            return false;
        }
        wcscpy_s(status_, L"saved for next launch");
        return true;
    }

    void Defaults() {
        draft_.enabled = 0; // default is passthrough
        draft_.mode = 0;
        draft_.radius = 4;
        draft_.gpu = 0;
        wcscpy_s(status_, L"defaults");
    }

  private:
    IFrcControl *control_ = nullptr;
    FrcActiveV1 active_{};
    FrcConfigV1 draft_{};
    FrcStageDescriptorV1 stage_{};
    FrcValidationV1 validation_{};
    FrcApplyV1 result_{};
    wchar_t status_[160] = L"";
    std::uint32_t locks_ = 0;
};
} // namespace pfvr
