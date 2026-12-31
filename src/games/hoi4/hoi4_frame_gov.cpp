#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <intrin.h>
#include "hoi4_frame_gov.h"
#include "hoi4_sim_accel.h"
#include "hoi4_sigs.h"
#include "hook_util.h"
#include "x64_len_dec.h"
#include <algorithm>
#include <atomic>
#include <cstring>

namespace hoi4_frame {

namespace {

using FnIdlerRender         = void(__fastcall*)(void* idler);
std::atomic<uint64_t> g_last_frontend_render_bits{0};
double                g_last_menu_present_ms     = 0.0;
bool                  g_frontend_render_hooked   = false;
FnIdlerRender         g_orig_frontend_render     = nullptr;

uint64_t DblToBits(double d) noexcept {
    uint64_t u = 0;
    std::memcpy(&u, &d, sizeof(u));
    return u;
}

double BitsToDbl(uint64_t u) noexcept {
    double d = 0.0;
    std::memcpy(&d, &u, sizeof(d));
    return d;
}

} // namespace

// ============================================================================
// FrameGovV2Engine — Deterministic MP-Aware Frame Governor v2 State Machine
// ============================================================================

uint64_t FrameGovV2Engine::MsToUs(double ms) noexcept {
    if (!(ms > 0.0)) return 0ULL;
    return static_cast<uint64_t>(ms * 1000.0);
}

void FrameGovV2Engine::Init(const FrameGovConfig& cfg) noexcept {
    cfg_ = cfg;
    cfg_.fg_speed5_render_ms         = std::clamp(cfg_.fg_speed5_render_ms, 4.0, 250.0);
    cfg_.mp_target_render_ms         = std::clamp(cfg_.mp_target_render_ms, 4.0, 250.0);
    cfg_.mp_interactive_render_ms    = std::clamp(cfg_.mp_interactive_render_ms, 4.0, 100.0);
    cfg_.mp_lag_rescue_duty_pct      = std::clamp(cfg_.mp_lag_rescue_duty_pct, 10u, 95u);
    cfg_.mp_lag_rescue_max_render_ms = std::clamp(cfg_.mp_lag_rescue_max_render_ms,
                                                  cfg_.mp_target_render_ms, 250.0);
    cfg_.entity_anim_interval_ms     = std::clamp(cfg_.entity_anim_interval_ms, 0.0, 500.0);
    if (cfg_.bg_render_interval_ms < 0.0) cfg_.bg_render_interval_ms = 0.0;

    ckit::frame::GovernorPolicy pol{};
    pol.unthrottle_background = true;
    pol.speed5_governor       = cfg_.fg_speed5_decouple;
    pol.fg_speed5_decouple    = cfg_.fg_speed5_decouple;
    pol.fg_speed5_render_ms   = cfg_.fg_speed5_render_ms;
    pol.bg_render_interval_ms = (cfg_.bg_render_interval_ms > 0.0) ? cfg_.bg_render_interval_ms : 350.0;
    pol.fg_idle_grace_ms      = cfg_.fg_idle_grace_ms;
    pol.idle_input_grace_ms   = cfg_.fg_idle_grace_ms;
    gov_.Init(pol);

    const uint32_t min_ms  = static_cast<uint32_t>(cfg_.mp_target_render_ms + 0.5);
    const uint32_t max_ms  = static_cast<uint32_t>(cfg_.mp_lag_rescue_max_render_ms + 0.5);
    const uint64_t hold_us = static_cast<uint64_t>(cfg_.mp_input_hold_ms) * 1000ULL;
    gov_.SetControllerBounds(min_ms, max_ms, 25u, hold_us);

    seen_first_tick_            = false;
    speed5_active_              = false;
    lag_rescue_active_          = false;
    has_duty_sample_            = false;
    prev_tick_start_ms_         = 0.0;
    prev_tick_end_ms_           = 0.0;
    ema_period_ms_              = 300.0;
    ema_duty_pct_               = 0.0;
    fast_streak_                = 0;
    last_render_ms_             = 0.0;
    last_input_ms_              = -1.0;
    last_anim_update_ms_        = 0.0;
    last_effective_interval_ms_ = 0.0;
    accum_anim_dt_              = 0.0f;
}

void FrameGovV2Engine::OnHourlyTick(double start_ms, double end_ms) noexcept {
    seen_first_tick_ = true;
    gov_.NotifySimActiveAt(end_ms);

    const double work_ms = (end_ms > start_ms) ? (end_ms - start_ms) : 0.0;
    if (work_ms > 0.0) {
        gov_.RecordSimTickUs(static_cast<uint64_t>(work_ms * 1000.0));
    }

    if (prev_tick_start_ms_ > 0.0) {
        const double period_ms = start_ms - prev_tick_start_ms_;
        const double gap_ms    = start_ms - prev_tick_end_ms_;

        if (period_ms > 0.0 && period_ms < 2500.0) {
            ema_period_ms_ = ema_period_ms_ * 0.75 + period_ms * 0.25;
            const double denom = (period_ms > 1.0) ? period_ms : 1.0;
            const double duty  = std::clamp((work_ms / denom) * 100.0, 0.0, 100.0);
            ema_duty_pct_ = has_duty_sample_ ? (ema_duty_pct_ * 0.75 + duty * 0.25) : duty;
            has_duty_sample_ = true;
        }

        // Speed 4 is capped at ~200ms/hour (5 ticks/sec). Speed 5 is uncapped:
        // either rolling period < 170ms/hr, OR late-game CPU-bound ticks with high duty cycle.
        const bool fast_now = (ema_period_ms_ < 170.0) || (work_ms >= 45.0 && gap_ms <= 35.0);
        if (fast_now) {
            if (fast_streak_ < 8) ++fast_streak_;
        } else {
            fast_streak_ = 0;
        }
        speed5_active_ = (fast_streak_ >= 3);
    }

    lag_rescue_active_ = cfg_.mp_all_speed_governor &&
                         cfg_.mp_lag_rescue_enable &&
                         has_duty_sample_ &&
                         (ema_duty_pct_ >= static_cast<double>(cfg_.mp_lag_rescue_duty_pct));

    prev_tick_start_ms_ = start_ms;
    prev_tick_end_ms_   = end_ms;
}

void FrameGovV2Engine::OnRenderCompleted(double start_ms, double end_ms) noexcept {
    last_render_ms_ = end_ms;
    gov_.NotifyRenderCompletedAt(end_ms);
    if (end_ms > start_ms) {
        const uint64_t render_us = static_cast<uint64_t>((end_ms - start_ms) * 1000.0);
        if (render_us > 0ULL) {
            gov_.RecordFrameRenderUs(MsToUs(end_ms), render_us);
        }
    }
}

void FrameGovV2Engine::NotifyInputAt(double now_ms) noexcept {
    last_input_ms_ = now_ms;
    gov_.notify_camera_input(MsToUs(now_ms));
}

VisualFrameDecision FrameGovV2Engine::EvaluateVisualFrame(double   now_ms,
                                                          bool     is_fg,
                                                          bool     mp_transfer_active,
                                                          uint32_t input_idle_ms,
                                                          bool     pending_input) noexcept {
    VisualFrameDecision dec{};

    const uint64_t now_us  = MsToUs(now_ms);
    const uint64_t hold_us = static_cast<uint64_t>(cfg_.mp_input_hold_ms) * 1000ULL;

    const bool os_input_recent = (cfg_.mp_input_hold_ms > 0u) && (input_idle_ms < cfg_.mp_input_hold_ms);
    if (pending_input || os_input_recent) {
        last_input_ms_ = now_ms;
        gov_.notify_camera_input(now_us);
    }

    const bool within_hold = (last_input_ms_ >= 0.0) &&
                             (now_ms >= last_input_ms_) &&
                             ((now_ms - last_input_ms_) < static_cast<double>(cfg_.mp_input_hold_ms));
    const bool is_interactive = pending_input || within_hold || gov_.is_camera_interactive(now_us, hold_us);

    // 1. MP Save Transfer active (lobby or hotjoin): cap lobby FPS to ~15 FPS so the main loop
    //    pumps CSendFileTransfer chunks at maximum rate, while waking instantly on user input.
    if (mp_transfer_active) {
        if (!cfg_.mp_all_speed_governor) {
            return dec;
        }
        if (pending_input) {
            dec.effective_interval_ms   = cfg_.mp_interactive_render_ms;
            last_effective_interval_ms_ = dec.effective_interval_ms;
            return dec;
        }
        const double target_ms = is_interactive ? cfg_.mp_interactive_render_ms : kMpTransferLobbyRenderMs;
        dec.effective_interval_ms   = target_ms;
        last_effective_interval_ms_ = target_ms;
        if (last_render_ms_ > 0.0 && now_ms >= last_render_ms_ && (now_ms - last_render_ms_) < target_ms) {
            dec.skip       = true;
            dec.is_mp_xfer = true;
        }
        return dec;
    }

    if (!seen_first_tick_) {
        return dec;
    }

    const bool sim_active = gov_.IsSimRecentlyActive(now_ms, 900.0);
    if (!sim_active) {
        lag_rescue_active_ = false;
        if (!cfg_.mp_all_speed_governor || !cfg_.mp_govern_when_paused) {
            return dec;
        }
    }

    // 2. Background / unfocused window throttle.
    if (!is_fg) {
        if (cfg_.bg_render_interval_ms > 0.0) {
            dec.effective_interval_ms   = cfg_.bg_render_interval_ms;
            last_effective_interval_ms_ = cfg_.bg_render_interval_ms;
            if (last_render_ms_ > 0.0 && now_ms >= last_render_ms_ &&
                (now_ms - last_render_ms_) < cfg_.bg_render_interval_ms) {
                dec.skip  = true;
                dec.is_bg = true;
            }
        }
        return dec;
    }

    // 3. Foreground: MP-Aware Frame Governor v2 (Speed 1..5 + Lag-Behind Rescue).
    if (cfg_.mp_all_speed_governor) {
        const bool rescue = sim_active &&
                            cfg_.mp_lag_rescue_enable &&
                            has_duty_sample_ &&
                            (ema_duty_pct_ >= static_cast<double>(cfg_.mp_lag_rescue_duty_pct));
        lag_rescue_active_    = rescue;
        dec.lag_rescue_active = rescue;

        // Pending Win32 mouse/keyboard input wakes with 0ms latency.
        if (pending_input) {
            dec.effective_interval_ms   = cfg_.mp_interactive_render_ms;
            last_effective_interval_ms_ = dec.effective_interval_ms;
            return dec;
        }

        double eff_ms = cfg_.mp_target_render_ms;
        if (is_interactive) {
            eff_ms = cfg_.mp_interactive_render_ms;
        } else {
            double steady_ms = cfg_.mp_target_render_ms;
            if (rescue) {
                const double thresh = static_cast<double>(cfg_.mp_lag_rescue_duty_pct);
                const double span   = ((100.0 - thresh) > 10.0) ? (100.0 - thresh) : 10.0;
                const double excess = std::clamp((ema_duty_pct_ - thresh) / span, 0.0, 1.0);
                const uint32_t w_q16 = ckit::frame::GovernorCore::EvalMinJerkQ16(
                    static_cast<uint64_t>(excess * 10000.0 + 0.5), 10000ULL);
                const double duty_target =
                    cfg_.mp_target_render_ms +
                    (cfg_.mp_lag_rescue_max_render_ms - cfg_.mp_target_render_ms) *
                    (static_cast<double>(w_q16) / 65536.0);

                steady_ms = duty_target;
                if (gov_.SmoothedRenderUs() > 0ULL) {
                    const uint32_t min_u = static_cast<uint32_t>(cfg_.mp_target_render_ms + 0.5);
                    const uint32_t max_u = static_cast<uint32_t>(cfg_.mp_lag_rescue_max_render_ms + 0.5);
                    const uint32_t int_u = static_cast<uint32_t>(cfg_.mp_interactive_render_ms + 0.5);
                    const uint32_t imc_u = gov_.ComputeAdaptiveIntervalMs(
                        now_us, min_u, max_u, int_u, hold_us,
                        static_cast<uint64_t>(kRampTauMs * 1000.0), 25u);
                    steady_ms = (std::max)(steady_ms, static_cast<double>(imc_u));
                }
                steady_ms = std::clamp(steady_ms, cfg_.mp_target_render_ms, cfg_.mp_lag_rescue_max_render_ms);
            }

            // Smooth C^2 minimum-jerk ramp from interactive interval back to steady_ms after input ends.
            if (last_input_ms_ >= 0.0 && steady_ms > cfg_.mp_interactive_render_ms) {
                const double hold_end_ms = last_input_ms_ + static_cast<double>(cfg_.mp_input_hold_ms);
                if (now_ms >= hold_end_ms) {
                    const double dt_ms = now_ms - hold_end_ms;
                    const uint32_t w_q16 = ckit::frame::GovernorCore::EvalMinJerkQ16(
                        MsToUs(dt_ms), MsToUs(kRampTauMs));
                    eff_ms = cfg_.mp_interactive_render_ms +
                             (steady_ms - cfg_.mp_interactive_render_ms) *
                             (static_cast<double>(w_q16) / 65536.0);
                } else {
                    eff_ms = cfg_.mp_interactive_render_ms;
                }
            } else {
                eff_ms = steady_ms;
            }
        }

        dec.effective_interval_ms   = eff_ms;
        last_effective_interval_ms_ = eff_ms;
        if (last_render_ms_ > 0.0 && now_ms >= last_render_ms_ && (now_ms - last_render_ms_) < eff_ms) {
            dec.skip = true;
        }
        return dec;
    }

    // 4. Legacy Speed-5-only fallback when mp_all_speed_governor == 0.
    if (cfg_.fg_speed5_decouple && speed5_active_) {
        dec.effective_interval_ms   = cfg_.fg_speed5_render_ms;
        last_effective_interval_ms_ = cfg_.fg_speed5_render_ms;
        dec.skip = gov_.ShouldSkipForegroundVisualsPure(now_ms, input_idle_ms, pending_input);
    }
    return dec;
}

bool FrameGovV2Engine::EvaluateEntityAnimSkip(double now_ms,
                                              bool   visual_frame_skipped,
                                              float  dt,
                                              float& out_use_dt) noexcept {
    // Strictly lockstep with CGraphicalMap::Update / CInGameIdler::Render.
    // Clausewitz's 0x002B6AC0 updates and submits per-frame 3D map entities (structures,
    // weather 3D models, units). Skipping it independently on a rendered frame leaves
    // those entities unsubmitted for that frame and causes rapid 3D model flickering.
    if (visual_frame_skipped) {
        accum_anim_dt_ += dt;
        if (accum_anim_dt_ > kMaxAccumAnimDt) accum_anim_dt_ = kMaxAccumAnimDt;
        out_use_dt = 0.0f;
        return true;
    }

    out_use_dt = dt + accum_anim_dt_;
    if (out_use_dt > kMaxAccumAnimDt) out_use_dt = kMaxAccumAnimDt;
    accum_anim_dt_       = 0.0f;
    last_anim_update_ms_ = now_ms;
    return false;
}

bool FrameGovV2Engine::ShouldSkipVsync(double now_ms, bool mp_transfer_active, bool in_main_menu) const noexcept {
    if (mp_transfer_active) {
        // Uncap 60 Hz VSync during MP save transfer/hotjoin so CTransfer pumps chunks at full wire rate.
        return true;
    }
    if (cfg_.startup_skip_vsync && !seen_first_tick_ && !in_main_menu) {
        return true;
    }
    if (lag_rescue_active_ && gov_.IsSimRecentlyActive(now_ms, 900.0)) {
        // Eliminate Present VSync blocking while Lag-Behind Rescue is active.
        return true;
    }
    if ((cfg_.startup_skip_vsync || cfg_.fg_speed5_decouple) && speed5_active_) {
        if (gov_.IsSimRecentlyActive(now_ms, 900.0)) {
            return true;
        }
    }
    return false;
}

// ============================================================================
// Live HOI4 Hooks
// ============================================================================

namespace {

FrameGovConfig   g_cfg{};
FrameGovV2Engine g_engine{};

using FnIdlerRender       = void(__fastcall*)(void* idler);
using FnGMapUpdate        = void(__fastcall*)(void* gmap, void* camera, float dt, void* idler, uint8_t flag);
using FnEntityAnimUpdate  = void(__fastcall*)(void* gmap, float dt);
using FnSwapChainPresent  = uint8_t(__fastcall*)(void* d3d_dev);
using FnScriptedWinMgrUpd = void(__fastcall*)(void* mgr);

FnIdlerRender       g_orig_render               = nullptr;
FnGMapUpdate        g_orig_gmap_update          = nullptr;
FnEntityAnimUpdate  g_orig_anim_update          = nullptr;
FnSwapChainPresent  g_orig_present              = nullptr;
FnScriptedWinMgrUpd g_orig_scripted_win_mgr_upd = nullptr;

constexpr double kScriptedGuiMaxStaleMs = 100.0;

uint32_t g_off_present_vsync = 0;

std::atomic<uint64_t> g_last_mp_xfer_tick_ms{0};

// Per-frame lockstep latch (main thread only)
bool   g_skip_render_this_frame = false;
bool   g_skip_was_bg            = false;
bool   g_skip_was_mp_xfer       = false;
bool   g_sgui_decision_valid    = false;
double g_sgui_decision_ms       = 0.0;
bool   g_sgui_skip_frame        = false;
bool   g_sgui_skip_was_bg       = false;
bool   g_sgui_skip_was_mp_xfer  = false;
double g_last_sgui_update_ms    = 0.0;
float  g_accum_gmap_dt          = 0.0f;

alignas(64) std::atomic<uint64_t> g_render_calls{0};
alignas(64) std::atomic<uint64_t> g_render_skipped_fg{0};
alignas(64) std::atomic<uint64_t> g_render_skipped_bg{0};
alignas(64) std::atomic<uint64_t> g_render_skipped_mp_xfer{0};
alignas(64) std::atomic<uint64_t> g_gmap_calls{0};
alignas(64) std::atomic<uint64_t> g_gmap_skipped{0};
alignas(64) std::atomic<uint64_t> g_anim_calls{0};
alignas(64) std::atomic<uint64_t> g_anim_skipped{0};
alignas(64) std::atomic<uint64_t> g_present_calls{0};
alignas(64) std::atomic<uint64_t> g_present_vsync_skipped{0};
alignas(64) std::atomic<uint64_t> g_scripted_gui_calls{0};
alignas(64) std::atomic<uint64_t> g_scripted_gui_skipped{0};

alignas(64) std::atomic<uint64_t> g_ema_duty_bits{0};
alignas(64) std::atomic<uint64_t> g_last_eff_interval_bits{0};
alignas(64) std::atomic<bool>     g_lag_rescue_stat{false};
alignas(64) std::atomic<bool>     g_bg_throttled_stat{false};

bool g_render_hooked       = false;
bool g_gmap_hooked         = false;
bool g_anim_hooked         = false;
bool g_present_hooked      = false;
bool g_scripted_gui_hooked = false;

inline VisualFrameDecision EvaluateLiveVisualFrame(double now_ms) noexcept {
    const bool     is_fg      = g_engine.IsProcessForeground(true);
    const bool     mp_active  = IsMpTransferRecentlyActive();
    const uint32_t idle_ms    = g_engine.GetInputIdleMs();
    const bool     pending_in = g_engine.HasPendingUserInputMessage();
    const VisualFrameDecision dec = g_engine.EvaluateVisualFrame(now_ms, is_fg, mp_active, idle_ms, pending_in);
    g_last_eff_interval_bits.store(DblToBits(dec.effective_interval_ms), std::memory_order_relaxed);
    g_lag_rescue_stat.store(dec.lag_rescue_active, std::memory_order_relaxed);
    g_bg_throttled_stat.store(!is_fg, std::memory_order_relaxed);
    return dec;
}

void __fastcall DetourScriptedWindowMgrUpdate(void* mgr) {
    hoi4_sim::PollCurrentGameWorldLifecycle();
    g_scripted_gui_calls.fetch_add(1, std::memory_order_relaxed);
    const double now_ms = g_engine.NowMs();
    const VisualFrameDecision dec = EvaluateLiveVisualFrame(now_ms);

    g_sgui_decision_valid   = true;
    g_sgui_decision_ms      = now_ms;
    g_sgui_skip_frame       = dec.skip;
    g_sgui_skip_was_bg      = dec.is_bg;
    g_sgui_skip_was_mp_xfer = dec.is_mp_xfer;

    const bool within_stale_cap =
        (g_last_sgui_update_ms > 0.0) &&
        (now_ms >= g_last_sgui_update_ms) &&
        ((now_ms - g_last_sgui_update_ms) < kScriptedGuiMaxStaleMs);

    if (dec.skip && within_stale_cap) {
        g_scripted_gui_skipped.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    g_orig_scripted_win_mgr_upd(mgr);
    g_last_sgui_update_ms = now_ms;
}

void __fastcall DetourGraphicalMapUpdate(void* gmap, void* camera, float dt, void* idler, uint8_t flag) {
    g_gmap_calls.fetch_add(1, std::memory_order_relaxed);
    const double now_ms = g_engine.NowMs();
    bool is_bg      = false;
    bool is_mp_xfer = false;
    bool skip       = false;
    if (g_sgui_decision_valid) {
        g_sgui_decision_valid = false;
        const double latch_age = now_ms - g_sgui_decision_ms;
        if (latch_age >= 0.0 && latch_age < 25.0) {
            is_bg      = g_sgui_skip_was_bg;
            is_mp_xfer = g_sgui_skip_was_mp_xfer;
            skip       = g_sgui_skip_frame && (is_bg || !g_engine.HasPendingUserInputMessage());
        } else {
            const VisualFrameDecision dec = EvaluateLiveVisualFrame(now_ms);
            is_bg      = dec.is_bg;
            is_mp_xfer = dec.is_mp_xfer;
            skip       = dec.skip;
        }
    } else {
        const VisualFrameDecision dec = EvaluateLiveVisualFrame(now_ms);
        is_bg      = dec.is_bg;
        is_mp_xfer = dec.is_mp_xfer;
        skip       = dec.skip;
    }

    if (skip) {
        g_accum_gmap_dt += dt;
        if (g_accum_gmap_dt > 0.1f) g_accum_gmap_dt = 0.1f;
        g_skip_render_this_frame = true;
        g_skip_was_bg            = is_bg;
        g_skip_was_mp_xfer       = is_mp_xfer;
        g_gmap_skipped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    g_skip_render_this_frame = false;
    g_skip_was_bg            = false;
    g_skip_was_mp_xfer       = false;
    const float use_dt = dt + g_accum_gmap_dt;
    g_accum_gmap_dt = 0.0f;
    g_orig_gmap_update(gmap, camera, use_dt, idler, flag);
}

void __fastcall DetourEntityAnimUpdate(void* gmap, float dt) {
    g_anim_calls.fetch_add(1, std::memory_order_relaxed);
    const double now_ms = g_engine.NowMs();
    const bool visual_skip = g_gmap_hooked && g_skip_render_this_frame;
    float use_dt = dt;
    if (g_engine.EvaluateEntityAnimSkip(now_ms, visual_skip, dt, use_dt)) {
        g_anim_skipped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    g_orig_anim_update(gmap, use_dt);
}

void __fastcall DetourInGameIdlerRender(void* idler) {
    hoi4_sim::PollCurrentGameWorldLifecycle();
    g_render_calls.fetch_add(1, std::memory_order_relaxed);

    if (g_gmap_hooked && g_skip_render_this_frame) {
        g_skip_render_this_frame = false;
        if (g_skip_was_bg)           g_render_skipped_bg.fetch_add(1, std::memory_order_relaxed);
        else if (g_skip_was_mp_xfer) g_render_skipped_mp_xfer.fetch_add(1, std::memory_order_relaxed);
        else                         g_render_skipped_fg.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    if (!g_gmap_hooked) {
        const double now_ms = g_engine.NowMs();
        const VisualFrameDecision dec = EvaluateLiveVisualFrame(now_ms);
        if (dec.skip) {
            if (dec.is_bg)           g_render_skipped_bg.fetch_add(1, std::memory_order_relaxed);
            else if (dec.is_mp_xfer) g_render_skipped_mp_xfer.fetch_add(1, std::memory_order_relaxed);
            else                     g_render_skipped_fg.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }

    const double start_ms = g_engine.NowMs();
    g_orig_render(idler);
    const double done_ms = g_engine.NowMs();
    g_engine.OnRenderCompleted(start_ms, done_ms);
}

void __fastcall DetourFrontEndIdlerRender(void* idler) {
    g_last_frontend_render_bits.store(DblToBits(g_engine.NowMs()), std::memory_order_relaxed);
    g_orig_frontend_render(idler);
}

uint8_t __fastcall DetourSwapChainPresent(void* d3d_dev) {
    hoi4_sim::PollCurrentGameWorldLifecycle();
    g_present_calls.fetch_add(1, std::memory_order_relaxed);

    const double now_ms = g_engine.NowMs();
    const double last_fe_ms = BitsToDbl(g_last_frontend_render_bits.load(std::memory_order_relaxed));
    const bool in_main_menu = g_frontend_render_hooked &&
                              (last_fe_ms > 0.0) &&
                              ((now_ms - last_fe_ms) >= 0.0) &&
                              ((now_ms - last_fe_ms) < 500.0);

    bool skip_vsync = false;
    const bool mp_active = IsMpTransferRecentlyActive();
    if (d3d_dev && g_off_present_vsync != 0) {
        skip_vsync = g_engine.ShouldSkipVsync(now_ms, mp_active, in_main_menu);
    }

    if (skip_vsync) {
        auto* vsync_byte = reinterpret_cast<uint8_t*>(d3d_dev) + g_off_present_vsync;
        const uint8_t orig = *vsync_byte;
        if (orig != 0) {
            *vsync_byte = 0;
            const uint8_t ret = g_orig_present(d3d_dev);
            *vsync_byte = orig;
            g_present_vsync_skipped.fetch_add(1, std::memory_order_relaxed);
            g_last_menu_present_ms = 0.0;
            return ret;
        }
    }

    if (in_main_menu && !mp_active && g_cfg.menu_fps_cap > 0u) {
        const bool vsync_on = (d3d_dev != nullptr && g_off_present_vsync != 0u) &&
                              (*reinterpret_cast<const uint8_t*>(
                                   reinterpret_cast<const uint8_t*>(d3d_dev) + g_off_present_vsync) != 0u);
        if (!vsync_on) {
            g_engine.PaceMainMenuFrame(1000.0 / static_cast<double>(g_cfg.menu_fps_cap), g_last_menu_present_ms);
        } else {
            g_last_menu_present_ms = 0.0;
        }
    } else {
        g_last_menu_present_ms = 0.0;
    }
    return g_orig_present(d3d_dev);
}

} // namespace

bool InitFrameGovernor(uintptr_t host_base, const FrameGovConfig& cfg) {
    g_cfg = cfg;
    if (g_cfg.menu_fps_cap > 0u && g_cfg.menu_fps_cap < 15u) {
        g_cfg.menu_fps_cap = 15u;
    } else if (g_cfg.menu_fps_cap > 1000u) {
        g_cfg.menu_fps_cap = 1000u;
    }
    g_last_frontend_render_bits.store(0, std::memory_order_relaxed);
    g_last_menu_present_ms = 0.0;
    g_engine.Init(g_cfg);

    if (!g_cfg.fg_speed5_decouple && !g_cfg.mp_all_speed_governor &&
        g_cfg.bg_render_interval_ms <= 0.0 && !g_cfg.startup_skip_vsync &&
        g_cfg.entity_anim_interval_ms <= 0.0 && g_cfg.menu_fps_cap == 0u) {
        return false;
    }

    const auto& s = hoi4_sigs::g_sigs;
    bool any = false;

    if (s.rva_ingame_idler_rndr && s.near_ingame_idler_rndr >= 5) {
        const uintptr_t addr = host_base + s.rva_ingame_idler_rndr;
        const size_t abs_len = sig_x64::AutoComputeNearLen(reinterpret_cast<const uint8_t*>(addr), 24, 14);
        void* orig = nullptr;
        if (eng::patch::InstallInlineAuto("HOI4_CInGameIdler_Render",
                                          addr,
                                          s.near_ingame_idler_rndr,
                                          abs_len ? abs_len : 14,
                                          reinterpret_cast<void*>(&DetourInGameIdlerRender),
                                          &orig)) {
            g_orig_render = reinterpret_cast<FnIdlerRender>(orig);
            g_render_hooked = true;
            any = true;
        }
    }

    if (s.rva_scripted_win_mgr_upd && s.near_scripted_win_mgr_upd >= 5) {
        const uintptr_t addr = host_base + s.rva_scripted_win_mgr_upd;
        const size_t abs_len = sig_x64::AutoComputeNearLen(reinterpret_cast<const uint8_t*>(addr), 24, 14);
        void* orig = nullptr;
        if (eng::patch::InstallInlineAuto("HOI4_CScriptedWindowMgr_Update",
                                          addr,
                                          s.near_scripted_win_mgr_upd,
                                          abs_len ? abs_len : 14,
                                          reinterpret_cast<void*>(&DetourScriptedWindowMgrUpdate),
                                          &orig)) {
            g_orig_scripted_win_mgr_upd = reinterpret_cast<FnScriptedWinMgrUpd>(orig);
            g_scripted_gui_hooked = true;
            any = true;
        }
    }

    if (s.rva_gmap_update && s.near_gmap_update >= 5) {
        const uintptr_t addr = host_base + s.rva_gmap_update;
        const size_t abs_len = sig_x64::AutoComputeNearLen(reinterpret_cast<const uint8_t*>(addr), 24, 14);
        void* orig = nullptr;
        if (eng::patch::InstallInlineAuto("HOI4_CGraphicalMap_Update",
                                          addr,
                                          s.near_gmap_update,
                                          abs_len ? abs_len : 14,
                                          reinterpret_cast<void*>(&DetourGraphicalMapUpdate),
                                          &orig)) {
            g_orig_gmap_update = reinterpret_cast<FnGMapUpdate>(orig);
            g_gmap_hooked = true;
            any = true;
        }
    }

    if (s.rva_entity_anim_update && s.near_entity_anim_update >= 5) {
        const uintptr_t addr = host_base + s.rva_entity_anim_update;
        const size_t abs_len = sig_x64::AutoComputeNearLen(reinterpret_cast<const uint8_t*>(addr), 24, 14);
        void* orig = nullptr;
        if (eng::patch::InstallInlineAuto("HOI4_CEntityAnim_Update",
                                          addr,
                                          s.near_entity_anim_update,
                                          abs_len ? abs_len : 14,
                                          reinterpret_cast<void*>(&DetourEntityAnimUpdate),
                                          &orig)) {
            g_orig_anim_update = reinterpret_cast<FnEntityAnimUpdate>(orig);
            g_anim_hooked = true;
            any = true;
        }
    }

    if ((g_cfg.startup_skip_vsync || g_cfg.menu_fps_cap > 0u) &&
        s.rva_frontend_idler_rndr && s.near_frontend_idler_rndr >= 5) {
        const uintptr_t addr = host_base + s.rva_frontend_idler_rndr;
        const size_t abs_len = sig_x64::AutoComputeNearLen(reinterpret_cast<const uint8_t*>(addr), 24, 14);
        void* orig = nullptr;
        if (eng::patch::InstallInlineAuto("HOI4_CFrontEndIdler_Render",
                                          addr,
                                          s.near_frontend_idler_rndr,
                                          abs_len ? abs_len : 14,
                                          reinterpret_cast<void*>(&DetourFrontEndIdlerRender),
                                          &orig)) {
            g_orig_frontend_render   = reinterpret_cast<FnIdlerRender>(orig);
            g_frontend_render_hooked = true;
            any = true;
        }
    }

    if ((g_cfg.startup_skip_vsync || g_cfg.fg_speed5_decouple || g_cfg.mp_all_speed_governor || g_cfg.menu_fps_cap > 0u) &&
        s.rva_swapchain_present && s.near_swapchain_present >= 5 && s.off_present_vsync != 0) {
        g_off_present_vsync = s.off_present_vsync;
        const uintptr_t addr = host_base + s.rva_swapchain_present;
        const size_t abs_len = sig_x64::AutoComputeNearLen(reinterpret_cast<const uint8_t*>(addr), 24, 14);
        void* orig = nullptr;
        if (eng::patch::InstallInlineAuto("HOI4_SwapChain_Present",
                                          addr,
                                          s.near_swapchain_present,
                                          abs_len ? abs_len : 14,
                                          reinterpret_cast<void*>(&DetourSwapChainPresent),
                                          &orig)) {
            g_orig_present = reinterpret_cast<FnSwapChainPresent>(orig);
            g_present_hooked = true;
            any = true;
        }
    }

    return any;
}

void NotifyHourlyTick(double start_ms, double end_ms) noexcept {
    g_engine.OnHourlyTick(start_ms, end_ms);
    g_ema_duty_bits.store(DblToBits(g_engine.EmaDutyPct()), std::memory_order_relaxed);
    g_lag_rescue_stat.store(g_engine.IsLagRescueActive(), std::memory_order_relaxed);
}

void NotifyMpTransferActive() noexcept {
    g_last_mp_xfer_tick_ms.store(GetTickCount64(), std::memory_order_relaxed);
}

bool IsMpTransferRecentlyActive() noexcept {
    const uint64_t last = g_last_mp_xfer_tick_ms.load(std::memory_order_relaxed);
    if (last == 0ULL) return false;
    return (GetTickCount64() - last) <= 3000ULL;
}

double NowMs() noexcept {
    return g_engine.NowMs();
}

FrameGovStats GetFrameGovStats() {
    FrameGovStats st{};
    st.render_calls               = g_render_calls.load(std::memory_order_relaxed);
    st.render_skipped_fg          = g_render_skipped_fg.load(std::memory_order_relaxed);
    st.render_skipped_bg          = g_render_skipped_bg.load(std::memory_order_relaxed);
    st.render_skipped_mp_xfer     = g_render_skipped_mp_xfer.load(std::memory_order_relaxed);
    st.gmap_calls                 = g_gmap_calls.load(std::memory_order_relaxed);
    st.gmap_skipped               = g_gmap_skipped.load(std::memory_order_relaxed);
    st.anim_calls                 = g_anim_calls.load(std::memory_order_relaxed);
    st.anim_skipped               = g_anim_skipped.load(std::memory_order_relaxed);
    st.present_calls              = g_present_calls.load(std::memory_order_relaxed);
    st.present_vsync_skipped      = g_present_vsync_skipped.load(std::memory_order_relaxed);
    st.render_hooked              = g_render_hooked;
    st.gmap_hooked                = g_gmap_hooked;
    st.anim_hooked                = g_anim_hooked;
    st.present_hooked             = g_present_hooked;
    st.scripted_gui_calls         = g_scripted_gui_calls.load(std::memory_order_relaxed);
    st.scripted_gui_skipped       = g_scripted_gui_skipped.load(std::memory_order_relaxed);
    st.scripted_gui_hooked        = g_scripted_gui_hooked;
    st.ema_duty_pct               = BitsToDbl(g_ema_duty_bits.load(std::memory_order_relaxed));
    st.last_effective_interval_ms = BitsToDbl(g_last_eff_interval_bits.load(std::memory_order_relaxed));
    st.smoothed_render_us         = g_engine.SmoothedRenderUs();
    st.render_p95_us              = g_engine.RenderP95Us();
    st.lag_rescue_active          = g_lag_rescue_stat.load(std::memory_order_relaxed);
    st.bg_throttled               = g_bg_throttled_stat.load(std::memory_order_relaxed);
    return st;
}

} // namespace hoi4_frame
