#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "hoi4_telemetry.h"
#include "hoi4_frame_gov.h"
#include "async_log.h"
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace hoi4_telemetry {

namespace {

constexpr double kWindowIntervalMs = 5000.0;
constexpr size_t kMaxWindowSamples = 1024u;

uint32_t g_ch             = eng::log::kInvalidChannel;
char     g_profile[64]    = "default";
bool     g_avx2_active    = false;
double   g_init_ms        = 0.0;
double   g_window_start_ms = 0.0;

double   g_work_samples[kMaxWindowSamples]{};
size_t   g_work_count     = 0u;
uint32_t g_hours_in_win   = 0u;
double   g_work_max       = 0.0;

uint64_t g_prev_render_calls = 0u;
uint64_t g_prev_render_skips = 0u;
uint64_t g_prev_anim_calls   = 0u;
uint64_t g_prev_anim_skips   = 0u;

void SanitizeJsonStr(const char* src, char* dst, size_t dst_cap) noexcept {
    if (!dst || dst_cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t w = 0u;
    for (size_t i = 0u; src[i] != '\0' && w + 1u < dst_cap; ++i) {
        const unsigned char c = static_cast<unsigned char>(src[i]);
        if (c < 0x20u || c == '"' || c == '\\') {
            dst[w++] = '_';
        } else {
            dst[w++] = static_cast<char>(c);
        }
    }
    dst[w] = '\0';
}

double ComputePercentile(double* arr, size_t n, double q) noexcept {
    if (!arr || n == 0u) return 0.0;
    std::sort(arr, arr + n);
    const size_t idx = static_cast<size_t>(q * static_cast<double>(n - 1u));
    return arr[(idx < n) ? idx : (n - 1u)];
}

void EmitWindowInternal(double now_ms) noexcept {
    if (g_ch == eng::log::kInvalidChannel || g_hours_in_win == 0u) return;

    const auto fg = hoi4_frame::GetFrameGovStats();
    const uint64_t cur_rc  = fg.render_calls;
    const uint64_t cur_rs  = fg.render_skipped_fg + fg.render_skipped_bg + fg.render_skipped_mp_xfer;
    const uint64_t cur_ac  = fg.anim_calls;
    const uint64_t cur_as  = fg.anim_skipped;

    const uint64_t d_rc = (cur_rc >= g_prev_render_calls) ? (cur_rc - g_prev_render_calls) : 0u;
    const uint64_t d_rs = (cur_rs >= g_prev_render_skips) ? (cur_rs - g_prev_render_skips) : 0u;
    const uint64_t d_ac = (cur_ac >= g_prev_anim_calls)   ? (cur_ac - g_prev_anim_calls)   : 0u;
    const uint64_t d_as = (cur_as >= g_prev_anim_skips)   ? (cur_as - g_prev_anim_skips)   : 0u;

    g_prev_render_calls = cur_rc;
    g_prev_render_skips = cur_rs;
    g_prev_anim_calls   = cur_ac;
    g_prev_anim_skips   = cur_as;

    const double dt_ms  = (now_ms > g_window_start_ms) ? (now_ms - g_window_start_ms) : 1.0;
    const double dt_sec = (dt_ms > 1.0) ? (dt_ms / 1000.0) : 0.001;
    const uint64_t rendered = (d_rc > d_rs) ? (d_rc - d_rs) : 0u;

    double sorted_buf[kMaxWindowSamples];
    const size_t n = (g_work_count <= kMaxWindowSamples) ? g_work_count : kMaxWindowSamples;
    if (n > 0u) {
        std::memcpy(sorted_buf, g_work_samples, n * sizeof(double));
    }

    TickWindowSample sample{};
    sample.ts_ms             = ElapsedMs(now_ms);
    sample.profile           = g_profile;
    sample.avx2_active       = g_avx2_active;
    sample.hours_in_window   = g_hours_in_win;
    sample.work_ms_p50       = ComputePercentile(sorted_buf, n, 0.50);
    sample.work_ms_p95       = ComputePercentile(sorted_buf, n, 0.95);
    sample.work_ms_max       = g_work_max;
    sample.duty_pct_ema      = fg.ema_duty_pct;
    sample.render_ms_p50     = static_cast<double>(fg.smoothed_render_us) / 1000.0;
    sample.fps_actual        = static_cast<double>(rendered) / dt_sec;
    sample.render_skip_pct   = (d_rc > 0u) ? (100.0 * static_cast<double>(d_rs) / static_cast<double>(d_rc)) : 0.0;
    sample.anim_skip_pct     = (d_ac > 0u) ? (100.0 * static_cast<double>(d_as) / static_cast<double>(d_ac)) : 0.0;
    sample.lag_rescue_active = fg.lag_rescue_active;
    sample.bg_throttled      = fg.bg_throttled;

    char line[768]{};
    if (FormatTickWindowJson(sample, line, sizeof(line))) {
        eng::log::AppendLine(g_ch, line);
    }

    g_work_count      = 0u;
    g_hours_in_win    = 0u;
    g_work_max        = 0.0;
    g_window_start_ms = now_ms;
}

} // namespace

bool FormatTickWindowJson(const TickWindowSample& s, char* out, size_t out_cap) noexcept {
    if (!out || out_cap < 64u) return false;
    char prof[64]{};
    SanitizeJsonStr((s.profile && s.profile[0]) ? s.profile : "default", prof, sizeof(prof));

    const int n = _snprintf_s(
        out, out_cap, _TRUNCATE,
        "{\"ts_ms\":%llu,\"kind\":\"tick_window\",\"profile\":\"%s\",\"avx2_active\":%s,"
        "\"hours_in_window\":%u,\"work_ms_p50\":%.2f,\"work_ms_p95\":%.2f,\"work_ms_max\":%.2f,"
        "\"duty_pct_ema\":%.2f,\"render_ms_p50\":%.2f,\"fps_actual\":%.2f,"
        "\"render_skip_pct\":%.2f,\"anim_skip_pct\":%.2f,"
        "\"lag_rescue_active\":%s,\"bg_throttled\":%s}",
        static_cast<unsigned long long>(s.ts_ms),
        prof,
        s.avx2_active ? "true" : "false",
        s.hours_in_window,
        s.work_ms_p50,
        s.work_ms_p95,
        s.work_ms_max,
        s.duty_pct_ema,
        s.render_ms_p50,
        s.fps_actual,
        s.render_skip_pct,
        s.anim_skip_pct,
        s.lag_rescue_active ? "true" : "false",
        s.bg_throttled ? "true" : "false");
    return n > 0;
}

bool FormatMpTransferJson(const MpTransferEvent& e, char* out, size_t out_cap) noexcept {
    if (!out || out_cap < 64u) return false;
    char ev[32]{};
    SanitizeJsonStr((e.event && e.event[0]) ? e.event : "completed", ev, sizeof(ev));

    const int n = _snprintf_s(
        out, out_cap, _TRUNCATE,
        "{\"ts_ms\":%llu,\"kind\":\"mp_transfer\",\"event\":\"%s\","
        "\"orig_bytes\":%llu,\"wire_bytes\":%llu,\"zstd_used\":%s,"
        "\"duration_sec\":%.3f,\"min_rtt_ms\":%.2f,\"srtt_ms\":%.2f,"
        "\"max_window\":%u,\"rtt_backoffs\":%u,\"early_retransmits\":%u,\"backpressure_pauses\":%u}",
        static_cast<unsigned long long>(e.ts_ms),
        ev,
        static_cast<unsigned long long>(e.orig_bytes),
        static_cast<unsigned long long>(e.wire_bytes),
        e.zstd_used ? "true" : "false",
        e.duration_sec,
        e.min_rtt_ms,
        e.srtt_ms,
        e.max_window,
        e.rtt_backoffs,
        e.early_retransmits,
        e.backpressure_pauses);
    return n > 0;
}

bool InitTelemetry(const char* log_dir,
                   const char* profile_name,
                   bool        avx2_active,
                   double      init_now_ms) noexcept {
    SanitizeJsonStr((profile_name && profile_name[0]) ? profile_name : "default", g_profile, sizeof(g_profile));
    g_avx2_active     = avx2_active;
    g_init_ms         = init_now_ms;
    g_window_start_ms = init_now_ms;
    g_work_count      = 0u;
    g_hours_in_win    = 0u;
    g_work_max        = 0.0;

    const auto fg = hoi4_frame::GetFrameGovStats();
    g_prev_render_calls = fg.render_calls;
    g_prev_render_skips = fg.render_skipped_fg + fg.render_skipped_bg + fg.render_skipped_mp_xfer;
    g_prev_anim_calls   = fg.anim_calls;
    g_prev_anim_skips   = fg.anim_skipped;

    if (!log_dir || !log_dir[0]) {
        g_ch = eng::log::kInvalidChannel;
        return false;
    }

    char path[512]{};
    _snprintf_s(path, sizeof(path), _TRUNCATE, "%shoi4_mp_telemetry.jsonl", log_dir);
    DeleteFileA(path);
    g_ch = eng::log::RegisterChannel(path);
    return g_ch != eng::log::kInvalidChannel;
}

void RecordHourlyTick(double now_ms, double work_ms) noexcept {
    if (g_ch == eng::log::kInvalidChannel) return;
    if (g_hours_in_win == 0u) {
        g_window_start_ms = (now_ms > work_ms) ? (now_ms - work_ms) : now_ms;
    }
    ++g_hours_in_win;
    if (work_ms > g_work_max) g_work_max = work_ms;
    if (g_work_count < kMaxWindowSamples) {
        g_work_samples[g_work_count++] = work_ms;
    }

    if (now_ms >= g_window_start_ms && (now_ms - g_window_start_ms) >= kWindowIntervalMs) {
        EmitWindowInternal(now_ms);
    }
}

void EmitMpTransferEvent(const MpTransferEvent& ev) noexcept {
    if (g_ch == eng::log::kInvalidChannel) return;
    char line[768]{};
    if (FormatMpTransferJson(ev, line, sizeof(line))) {
        eng::log::AppendLine(g_ch, line);
    }
}

void FlushPendingWindow(double now_ms) noexcept {
    EmitWindowInternal(now_ms);
}

uint64_t ElapsedMs(double now_ms) noexcept {
    if (now_ms <= g_init_ms) return 0ULL;
    return static_cast<uint64_t>(now_ms - g_init_ms);
}

} // namespace hoi4_telemetry
