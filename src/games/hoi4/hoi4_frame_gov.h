#pragma once
#include <cstdint>
#include "frame_governor_core.h"

namespace hoi4_frame {

struct FrameGovConfig {
    // Legacy keys (backward compatible)
    bool     fg_speed5_decouple    = true;
    double   fg_speed5_render_ms   = 16.0;
    uint32_t fg_idle_grace_ms      = 0u;
    double   bg_render_interval_ms = 350.0;
    bool     startup_skip_vsync    = true;
    uint32_t menu_fps_cap          = 60u;

    // v1.0 MP-Aware Frame Governor v2
    bool     mp_all_speed_governor       = false;
    double   mp_target_render_ms         = 22.0;
    double   mp_interactive_render_ms    = 16.0;
    uint32_t mp_input_hold_ms            = 250u;
    bool     mp_lag_rescue_enable        = true;
    uint32_t mp_lag_rescue_duty_pct      = 55u;
    double   mp_lag_rescue_max_render_ms = 66.0;
    double   entity_anim_interval_ms     = 0.0;
    bool     mp_govern_when_paused       = false;
};

struct FrameGovStats {
    uint64_t render_calls           = 0;
    uint64_t render_skipped_fg      = 0;
    uint64_t render_skipped_bg      = 0;
    uint64_t render_skipped_mp_xfer = 0;
    uint64_t gmap_calls             = 0;
    uint64_t gmap_skipped           = 0;
    uint64_t anim_calls             = 0;
    uint64_t anim_skipped           = 0;
    uint64_t present_calls          = 0;
    uint64_t present_vsync_skipped  = 0;
    bool     render_hooked          = false;
    bool     gmap_hooked            = false;
    bool     anim_hooked            = false;
    bool     present_hooked         = false;
    uint64_t scripted_gui_calls     = 0;
    uint64_t scripted_gui_skipped   = 0;
    bool     scripted_gui_hooked    = false;

    // v2 live diagnostics (consumed by MP telemetry)
    double   ema_duty_pct               = 0.0;
    double   last_effective_interval_ms = 0.0;
    uint64_t smoothed_render_us         = 0;
    uint64_t render_p95_us              = 0;
    bool     lag_rescue_active          = false;
    bool     bg_throttled               = false;
};

struct VisualFrameDecision {
    bool   skip                  = false;
    bool   is_bg                 = false;
    bool   is_mp_xfer            = false;
    bool   lag_rescue_active     = false;
    double effective_interval_ms = 0.0;
};

// Deterministic state machine backing both live hooks and offline unit tests.
class FrameGovV2Engine {
public:
    static constexpr double kMpTransferLobbyRenderMs = 66.0;
    static constexpr double kRampTauMs               = 500.0;
    static constexpr float  kMaxAccumAnimDt          = 0.25f;

    void Init(const FrameGovConfig& cfg) noexcept;

    void OnHourlyTick(double start_ms, double end_ms) noexcept;

    void OnRenderCompleted(double start_ms, double end_ms) noexcept;

    void NotifyInputAt(double now_ms) noexcept;

    VisualFrameDecision EvaluateVisualFrame(double   now_ms,
                                            bool     is_fg,
                                            bool     mp_transfer_active,
                                            uint32_t input_idle_ms,
                                            bool     pending_input) noexcept;

    // Returns true if entity animation update should be skipped (dt accumulated internally).
    // Strictly 1:1 lockstepped with visual_frame_skipped: Clausewitz's CEntityAnim::Update
    // submits per-frame 3D map entities (structures, weather clouds/storms, units), so
    // skipping it on a rendered frame causes those 3D models to flicker rapidly.
    // When returning false, out_use_dt receives dt + accumulated dt (clamped to kMaxAccumAnimDt).
    bool EvaluateEntityAnimSkip(double now_ms,
                                bool   visual_frame_skipped,
                                float  dt,
                                float& out_use_dt) noexcept;

    bool ShouldSkipVsync(double now_ms, bool mp_transfer_active, bool in_main_menu = false) const noexcept;

    void PaceMainMenuFrame(double target_frame_ms, double& last_present_ms) noexcept {
        gov_.PaceMainMenuFrame(target_frame_ms, last_present_ms);
    }

    double NowMs() const noexcept { return gov_.NowMs(); }
    bool   HasPendingUserInputMessage() const noexcept { return gov_.HasPendingUserInputMessage(); }
    uint32_t GetInputIdleMs() const noexcept { return gov_.GetInputIdleMs(); }
    bool   IsProcessForeground(bool fallback_val) const noexcept { return gov_.IsProcessForeground(fallback_val); }

    double   EmaDutyPct() const noexcept { return ema_duty_pct_; }
    double   LastEffectiveIntervalMs() const noexcept { return last_effective_interval_ms_; }
    bool     IsLagRescueActive() const noexcept { return lag_rescue_active_; }
    bool     IsSpeed5Active() const noexcept { return speed5_active_; }
    bool     HasSeenFirstTick() const noexcept { return seen_first_tick_; }
    uint64_t SmoothedRenderUs() const noexcept { return gov_.SmoothedRenderUs(); }
    uint64_t RenderP95Us() const noexcept { return gov_.RenderP95Us(); }
    uint64_t SmoothedSimUs() const noexcept { return gov_.SmoothedSimUs(); }

private:
    static uint64_t MsToUs(double ms) noexcept;

    FrameGovConfig          cfg_{};
    ckit::frame::GovernorCore gov_{};
    bool                    seen_first_tick_            = false;
    bool                    speed5_active_              = false;
    bool                    lag_rescue_active_          = false;
    bool                    has_duty_sample_            = false;
    double                  prev_tick_start_ms_         = 0.0;
    double                  prev_tick_end_ms_           = 0.0;
    double                  ema_period_ms_              = 300.0;
    double                  ema_duty_pct_               = 0.0;
    int                     fast_streak_                = 0;
    double                  last_render_ms_             = 0.0;
    double                  last_input_ms_              = -1.0;
    double                  last_anim_update_ms_        = 0.0;
    double                  last_effective_interval_ms_ = 0.0;
    float                   accum_anim_dt_              = 0.0f;
};

bool InitFrameGovernor(uintptr_t host_base, const FrameGovConfig& cfg);

void NotifyHourlyTick(double start_ms, double end_ms) noexcept;

void NotifyMpTransferActive() noexcept;

bool IsMpTransferRecentlyActive() noexcept;

double NowMs() noexcept;

FrameGovStats GetFrameGovStats();

}
