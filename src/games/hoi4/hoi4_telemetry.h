#pragma once
#include <cstddef>
#include <cstdint>

namespace hoi4_telemetry {

struct TickWindowSample {
    uint64_t ts_ms             = 0;
    const char* profile        = "default";
    bool     avx2_active       = false;
    uint32_t hours_in_window   = 0;
    double   work_ms_p50       = 0.0;
    double   work_ms_p95       = 0.0;
    double   work_ms_max       = 0.0;
    double   duty_pct_ema      = 0.0;
    double   render_ms_p50     = 0.0;
    double   fps_actual        = 0.0;
    double   render_skip_pct   = 0.0;
    double   anim_skip_pct     = 0.0;
    bool     lag_rescue_active = false;
    bool     bg_throttled      = false;
};

struct MpTransferEvent {
    uint64_t ts_ms               = 0;
    const char* event            = "completed";
    uint64_t orig_bytes          = 0;
    uint64_t wire_bytes          = 0;
    bool     zstd_used           = false;
    double   duration_sec        = 0.0;
    double   min_rtt_ms          = 0.0;
    double   srtt_ms             = 0.0;
    uint32_t max_window          = 0;
    uint32_t rtt_backoffs        = 0;
    uint32_t early_retransmits   = 0;
    uint32_t backpressure_pauses = 0;
};

// Pure JSONL formatters (unit-testable offline without file I/O)
bool FormatTickWindowJson(const TickWindowSample& s, char* out, size_t out_cap) noexcept;
bool FormatMpTransferJson(const MpTransferEvent& e, char* out, size_t out_cap) noexcept;

// Registers <log_dir>\hoi4_mp_telemetry.jsonl on eng::log async background drain channel.
bool InitTelemetry(const char* log_dir,
                   const char* profile_name,
                   bool        avx2_active,
                   double      init_now_ms) noexcept;

// Called once per CHourlyTick on main thread; emits tick_window line every >= 5000ms.
void RecordHourlyTick(double now_ms, double work_ms) noexcept;

// Emits a single mp_transfer event line immediately via lock-free async logger.
void EmitMpTransferEvent(const MpTransferEvent& ev) noexcept;

// Flushes any accumulated partial tick_window before process exit.
void FlushPendingWindow(double now_ms) noexcept;

uint64_t ElapsedMs(double now_ms) noexcept;

} // namespace hoi4_telemetry
