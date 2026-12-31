#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "hoi4_mp_accel.h"
#include "hoi4_telemetry.h"
#include "hoi4_frame_gov.h"
#include "hoi4_sigs.h"
#include "hook_util.h"
#include "mp_transfer.h"
#include "x64_len_dec.h"
#include "zlib_ng_bridge.h"
#include <zstd.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

namespace hoi4_mp {

namespace {
constexpr int32_t kMaxTrackedChunks = 65536; // Up to 1 GB transfer (65536 * 16 KB)
} // namespace

// ============================================================================
// Pure Adaptive Window Controller v2
// (Low-Burst Init + RFC 6298 SRTT/RTTVAR + Delay-Based Backoff +
//  Per-Chunk Selective Early RTO + BBR Pacing + Whole-Transfer Stall Fallback)
// ============================================================================

void TransferWindowController::Configure(const MpAccelConfig& cfg) noexcept {
    max_window_            = std::clamp(cfg.max_in_flight_chunks, kHardMinWindow, kHardMaxWindow);
    min_window_            = std::clamp(cfg.min_in_flight_chunks, kHardMinWindow, max_window_);
    init_window_           = std::clamp(cfg.init_in_flight_chunks, min_window_, max_window_);
    init_burst_            = std::clamp(cfg.init_burst_chunks, 1u, init_window_);
    bbr_pacing_            = cfg.bbr_pacing;
    rtt_backoff_enable_    = cfg.rtt_backoff_enable;
    rtt_inflate_ratio_pct_ = std::clamp(cfg.rtt_inflate_ratio_pct, 110u, 500u);
    rtt_inflate_margin_ms_ = std::clamp(cfg.rtt_inflate_margin_ms, 5u, 500u);
    per_chunk_rto_enable_  = cfg.per_chunk_rto_enable;
    per_chunk_rto_min_sec_ = std::clamp(cfg.per_chunk_rto_min_sec, 0.5, 10.0);
    per_chunk_rto_max_sec_ = std::clamp(cfg.per_chunk_rto_max_sec, per_chunk_rto_min_sec_, 30.0);
    retransmit_sec_        = (cfg.retransmit_timeout_sec >= 2.0) ? cfg.retransmit_timeout_sec : 2.0;
    max_retransmits_       = cfg.max_retransmit_rounds;
}

void TransferWindowController::Reset() noexcept {
    for (auto& s : slots_) {
        s.ReleaseDynamic();
        s = Slot{};
    }
}

void TransferWindowController::EnsureChunkTracking(Slot& s, int32_t total_chunks) noexcept {
    if (!per_chunk_rto_enable_ || total_chunks <= 0) return;
    const size_t want = static_cast<size_t>((std::min)(total_chunks, kMaxTrackedChunks));
    if (s.chunk_sent_ts.size() >= want) return;
    try {
        s.chunk_sent_ts.resize(want, 0.0);
        s.chunk_retransmit_cnt.resize(want, 0u);
    } catch (...) {
        s.ReleaseDynamic();
    }
}

double TransferWindowController::ComputeSlotRto(const Slot& s) const noexcept {
    if (!s.has_rtt_sample) {
        return std::clamp(3.5, per_chunk_rto_min_sec_, per_chunk_rto_max_sec_);
    }
    const double var_term = (std::max)(4.0 * s.rttvar_sec, 0.5);
    return std::clamp(s.srtt_sec + var_term, per_chunk_rto_min_sec_, per_chunk_rto_max_sec_);
}

TransferTelemetrySnapshot TransferWindowController::MakeSnapshot(const Slot& s, double now_sec) const noexcept {
    TransferTelemetrySnapshot snap{};
    snap.orig_bytes          = s.orig_bytes ? s.orig_bytes : (static_cast<uint64_t>((std::max)(s.total_chunks, 0)) * 16384ULL);
    snap.wire_bytes          = s.wire_bytes ? s.wire_bytes : snap.orig_bytes;
    snap.zstd_used           = s.zstd_used;
    snap.duration_sec        = (now_sec > s.start_sec) ? (now_sec - s.start_sec) : 0.0;
    snap.min_rtt_ms          = s.has_rtt_sample ? (s.min_rtt_sec * 1000.0) : 0.0;
    snap.srtt_ms             = s.has_rtt_sample ? (s.srtt_sec * 1000.0) : 0.0;
    snap.max_window          = s.peak_window;
    snap.rtt_backoffs        = s.rtt_backoff_count;
    snap.early_retransmits   = s.early_retransmit_cnt;
    snap.backpressure_pauses = s.backpressure_cnt;
    snap.valid               = true;
    return snap;
}

int TransferWindowController::FindSlot(uintptr_t key) const noexcept {
    if (key == 0u) return -1;
    for (size_t i = 0; i < kMaxSlots; ++i) {
        if (slots_[i].active && slots_[i].key == key) return static_cast<int>(i);
    }
    return -1;
}

int TransferWindowController::AcquireSlot(uintptr_t key, int32_t total_chunks, double now_sec) noexcept {
    int idx = FindSlot(key);
    if (idx >= 0) {
        if (total_chunks > 0) {
            slots_[idx].total_chunks = total_chunks;
            EnsureChunkTracking(slots_[idx], total_chunks);
        }
        return idx;
    }
    for (size_t i = 0; i < kMaxSlots; ++i) {
        if (!slots_[i].active) {
            idx = static_cast<int>(i);
            break;
        }
    }
    if (idx < 0) {
        idx = 0;
        for (size_t i = 1; i < kMaxSlots; ++i) {
            if (slots_[i].last_progress_sec < slots_[idx].last_progress_sec) {
                idx = static_cast<int>(i);
            }
        }
    }
    Slot& s = slots_[idx];
    s.ReleaseDynamic();
    s = Slot{};
    s.key                  = key;
    s.total_chunks         = total_chunks;
    s.target_window        = init_window_;
    s.peak_window          = init_window_;
    s.start_sec            = now_sec;
    s.last_progress_sec    = now_sec;
    s.last_ack_sec         = now_sec;
    s.last_refill_sec      = now_sec;
    s.min_rtt_sec          = 0.05;
    s.min_rtt_stamp_sec    = now_sec;
    s.srtt_sec             = 0.05;
    s.rttvar_sec           = 0.025;
    s.last_rtt_backoff_sec = now_sec - 10.0;
    s.last_rto_scan_sec    = now_sec - 1.0;
    s.gain_cycle_stamp_sec = now_sec;
    s.gain_cycle_idx       = 0u;
    for (size_t i = 0; i < kRttRingSize; ++i) {
        s.send_ts[i]       = 0.0;
        s.send_chunk_id[i] = -1;
    }
    // Low-burst initialization: never exceed min(init_burst_, init_window_)
    s.token_bucket = static_cast<double>((std::min)(init_burst_, init_window_));
    s.active       = true;
    EnsureChunkTracking(s, total_chunks);
    return idx;
}

uint32_t TransferWindowController::OnStart(uintptr_t key,
                                           int32_t   total_chunks,
                                           double    now_sec,
                                           uint64_t  orig_bytes,
                                           uint64_t  wire_bytes,
                                           bool      zstd_used) noexcept {
    if (key == 0u) return init_window_;
    int idx = FindSlot(key);
    if (idx >= 0) {
        slots_[idx].ReleaseDynamic();
        slots_[idx].active = false;
        slots_[idx].key    = 0u;
    }
    idx = AcquireSlot(key, total_chunks, now_sec);
    Slot& s      = slots_[idx];
    s.orig_bytes = orig_bytes;
    s.wire_bytes = wire_bytes;
    s.zstd_used  = zstd_used;
    return s.target_window;
}

bool TransferWindowController::OnDestroyed(uintptr_t key,
                                           double    now_sec,
                                           TransferTelemetrySnapshot* out_snap) noexcept {
    if (out_snap) *out_snap = TransferTelemetrySnapshot{};
    const int idx = FindSlot(key);
    if (idx >= 0) {
        if (out_snap) {
            *out_snap = MakeSnapshot(slots_[idx], now_sec);
        }
        slots_[idx].ReleaseDynamic();
        slots_[idx].active = false;
        slots_[idx].key    = 0u;
        return true;
    }
    return false;
}

uint32_t TransferWindowController::GetTargetWindow(uintptr_t key, int32_t total_chunks, double now_sec) noexcept {
    if (key == 0u) return init_window_;
    const int idx = AcquireSlot(key, total_chunks, now_sec);
    return slots_[idx].target_window;
}

void TransferWindowController::OnChunkDispatched(uintptr_t key, int32_t chunk_idx, double now_sec) noexcept {
    if (key == 0u || chunk_idx < 0) return;
    const int idx = FindSlot(key);
    if (idx < 0) return;
    Slot& s = slots_[idx];
    const size_t ring_pos     = static_cast<size_t>(chunk_idx) & kRttRingMask;
    s.send_ts[ring_pos]       = now_sec;
    s.send_chunk_id[ring_pos] = chunk_idx;
    s.last_dispatch_sec       = now_sec;

    const size_t ci = static_cast<size_t>(chunk_idx);
    if (ci < s.chunk_sent_ts.size()) {
        s.chunk_sent_ts[ci] = now_sec;
    }
}

uint32_t TransferWindowController::OnAckProgress(uintptr_t key,
                                                 int32_t   acked_total,
                                                 int32_t   total_chunks,
                                                 double    now_sec,
                                                 bool&     out_completed,
                                                 int32_t   acked_chunk_idx,
                                                 bool*     out_rtt_backoff,
                                                 TransferTelemetrySnapshot* out_snap) noexcept {
    out_completed = false;
    if (out_rtt_backoff) *out_rtt_backoff = false;
    if (out_snap) *out_snap = TransferTelemetrySnapshot{};
    if (key == 0u) return init_window_;
    const int idx = AcquireSlot(key, total_chunks, now_sec);
    Slot& s = slots_[idx];
    if (acked_total <= s.last_acked_total) return s.target_window;
    const int32_t delta_acked = acked_total - s.last_acked_total;
    const double ack_dt = now_sec - s.last_ack_sec;
    if (ack_dt >= 0.005) {
        const double inst_cps = static_cast<double>(delta_acked) / ack_dt;
        s.btl_bw_cps = (s.btl_bw_cps > 0.0)
                           ? (std::max)(s.btl_bw_cps * 0.92, inst_cps)
                           : inst_cps;
        s.last_ack_sec = now_sec;
    }
    s.last_acked_total = acked_total;
    s.retransmit_rounds = 0u;
    // Per-chunk RTT measurement (Karn's algorithm: ignore retransmitted chunks for RTT estimation)
    double rtt = 0.0;
    bool   allow_rtt = true;
    if (acked_chunk_idx >= 0) {
        const size_t ci = static_cast<size_t>(acked_chunk_idx);
        if (ci < s.chunk_sent_ts.size()) {
            if (s.chunk_retransmit_cnt[ci] > 0u) {
                allow_rtt = false;
            } else if (s.chunk_sent_ts[ci] > 0.0 && now_sec > s.chunk_sent_ts[ci]) {
                rtt = now_sec - s.chunk_sent_ts[ci];
            }
            s.chunk_sent_ts[ci] = 0.0;
        }
        const size_t ring_pos = static_cast<size_t>(acked_chunk_idx) & kRttRingMask;
        if (s.send_chunk_id[ring_pos] == acked_chunk_idx) {
            if (allow_rtt && rtt <= 0.0 && s.send_ts[ring_pos] > 0.0 && now_sec > s.send_ts[ring_pos]) {
                rtt = now_sec - s.send_ts[ring_pos];
            }
            s.send_chunk_id[ring_pos] = -1;
        }
    } else if (s.last_dispatch_sec > 0.0 && now_sec > s.last_dispatch_sec) {
        rtt = now_sec - s.last_dispatch_sec;
    }

    bool backed_off = false;
    if (allow_rtt && rtt >= 0.005 && rtt <= 5.0) {
        if (!s.has_rtt_sample) {
            s.min_rtt_sec       = rtt;
            s.min_rtt_stamp_sec = now_sec;
            s.srtt_sec          = rtt;
            s.rttvar_sec        = rtt * 0.5;
            s.has_rtt_sample    = true;
        } else {
            // RFC 6298 EWMA update: beta=1/4, alpha=1/8
            const double err = std::fabs(s.srtt_sec - rtt);
            s.rttvar_sec = 0.75 * s.rttvar_sec + 0.25 * err;
            s.srtt_sec   = 0.875 * s.srtt_sec + 0.125 * rtt;
            if (rtt < s.min_rtt_sec || (now_sec - s.min_rtt_stamp_sec) > 10.0) {
                s.min_rtt_sec       = rtt;
                s.min_rtt_stamp_sec = now_sec;
            }
        }

        // Delay-Based Backoff: detect standing queue / RTT inflation before packet loss occurs
        if (rtt_backoff_enable_ && s.has_rtt_sample) {
            const double inflate_thresh =
                s.min_rtt_sec * (static_cast<double>(rtt_inflate_ratio_pct_) / 100.0) +
                static_cast<double>(rtt_inflate_margin_ms_) * 0.001;
            if (s.srtt_sec > inflate_thresh) {
                ++s.rtt_inflate_streak;
                const double cooldown = (std::max)(s.srtt_sec, 0.05);
                if (s.rtt_inflate_streak >= 2u && (now_sec - s.last_rtt_backoff_sec) >= cooldown) {
                    const uint32_t reduced = (s.target_window * 3u) / 4u;
                    s.target_window        = (std::max)(min_window_, reduced);
                    s.token_bucket        *= 0.5;
                    s.gain_cycle_idx       = 1u; // ProbeBW Drain phase (0.75x)
                    s.gain_cycle_stamp_sec = now_sec;
                    s.ack_streak           = 0u;
                    s.rtt_inflate_streak   = 0u;
                    s.last_rtt_backoff_sec = now_sec;
                    ++s.rtt_backoff_count;
                    backed_off = true;
                    if (out_rtt_backoff) *out_rtt_backoff = true;
                }
            } else {
                s.rtt_inflate_streak = 0u;
            }
        }
    }

    s.last_progress_sec   = now_sec;
    s.backpressure_streak = 0u;

    if (total_chunks > 0 && acked_total >= total_chunks) {
        if (out_snap) {
            *out_snap = MakeSnapshot(s, now_sec);
        }
        s.ReleaseDynamic();
        s.active      = false;
        s.key         = 0u;
        out_completed = true;
        return init_window_;
    }

    if (!backed_off) {
        ++s.ack_streak;
        if (s.ack_streak >= 4u) {
            s.ack_streak = 0u;
            if (s.target_window < max_window_) {
                ++s.target_window;
                if (s.target_window > s.peak_window) {
                    s.peak_window = s.target_window;
                }
            }
        }
    }
    return s.target_window;
}

uint32_t TransferWindowController::OnBackpressure(uintptr_t key, double now_sec) noexcept {
    if (key == 0u) return min_window_;
    const int idx = FindSlot(key);
    if (idx < 0) return min_window_;
    Slot& s = slots_[idx];
    s.ack_streak = 0u;
    s.token_bucket *= 0.5;
    if (s.btl_bw_cps > 0.0) {
        s.btl_bw_cps *= 0.75;
    }
    // Enter BBR ProbeBW Drain phase (0.75x) immediately on backpressure.
    s.gain_cycle_idx       = 1u;
    s.gain_cycle_stamp_sec = now_sec;
    ++s.backpressure_cnt;
    ++s.backpressure_streak;
    if (s.backpressure_streak >= 2u && s.target_window > min_window_) {
        s.target_window       = (std::max)(min_window_, s.target_window / 2u);
        s.backpressure_streak = 0u;
    }
    return s.target_window;
}

uint32_t TransferWindowController::AcquirePacingBudget(uintptr_t key,
                                                       int32_t   in_flight,
                                                       uint32_t  desired_chunks,
                                                       double    now_sec) noexcept {
    if (desired_chunks == 0u) return 0u;
    if (!bbr_pacing_ || key == 0u) return desired_chunks;
    const int idx = FindSlot(key);
    if (idx < 0) return desired_chunks;
    Slot& s = slots_[idx];

    const double rtt = std::clamp(s.min_rtt_sec, 0.005, 2.0);
    if (s.gain_cycle_stamp_sec <= 0.0) {
        s.gain_cycle_stamp_sec = now_sec;
    } else if ((now_sec - s.gain_cycle_stamp_sec) >= rtt) {
        const uint64_t steps = static_cast<uint64_t>((now_sec - s.gain_cycle_stamp_sec) / rtt);
        s.gain_cycle_idx = static_cast<uint8_t>((static_cast<uint64_t>(s.gain_cycle_idx) + steps) & 7ULL);
        s.gain_cycle_stamp_sec = now_sec;
    }
    const double gain            = kProbeBwGains[s.gain_cycle_idx & 7u];
    const double win_rate        = static_cast<double>(s.target_window) / rtt;
    const double pacing_rate_cps = gain * (std::max)(s.btl_bw_cps, win_rate);
    const double max_burst       = static_cast<double>(std::clamp(s.target_window / 3u, min_window_, 16u));

    if (now_sec > s.last_refill_sec) {
        s.token_bucket = (std::min)(max_burst, s.token_bucket + (now_sec - s.last_refill_sec) * pacing_rate_cps);
        s.last_refill_sec = now_sec;
    }

    const uint32_t cur_flt       = (in_flight > 0) ? static_cast<uint32_t>(in_flight) : 0u;
    const uint32_t floor_avail   = (cur_flt < min_window_) ? (min_window_ - cur_flt) : 0u;
    const uint32_t bucket_avail  = (s.token_bucket >= 1.0) ? static_cast<uint32_t>(s.token_bucket) : 0u;
    const uint32_t grant         = (std::min)(desired_chunks, (std::max)(floor_avail, bucket_avail));
    if (grant > 0u) {
        s.token_bucket      = (std::max)(0.0, s.token_bucket - static_cast<double>(grant));
        s.last_dispatch_sec = now_sec;
    }
    return grant;
}

uint32_t TransferWindowController::CollectEarlyRetransmits(uintptr_t      key,
                                                           const uint8_t* acked_flags,
                                                           int32_t        acked_count,
                                                           double         now_sec,
                                                           int32_t*       out_chunks,
                                                           uint32_t       max_out) noexcept {
    if (!per_chunk_rto_enable_ || key == 0u || !acked_flags || acked_count <= 0 || !out_chunks || max_out == 0u) {
        return 0u;
    }
    const int idx = FindSlot(key);
    if (idx < 0) return 0u;
    Slot& s = slots_[idx];
    if (s.chunk_sent_ts.empty()) return 0u;

    // 250ms scan cooldown to avoid scanning on every packet pump
    if ((now_sec - s.last_rto_scan_sec) < kRtoScanCooldownSec) {
        return 0u;
    }
    s.last_rto_scan_sec = now_sec;

    const double   rto   = ComputeSlotRto(s);
    const uint32_t cap   = (std::min)(max_out, kMaxEarlyRetxPerPump);
    const size_t   limit = (std::min)({
        static_cast<size_t>(acked_count),
        static_cast<size_t>((std::max)(s.total_chunks, 0)),
        s.chunk_sent_ts.size()
    });

    uint32_t found = 0u;
    for (size_t i = 0u; i < limit && found < cap; ++i) {
        if (acked_flags[i] != 0u) {
            s.chunk_sent_ts[i] = 0.0;
            continue;
        }
        const double sent_at = s.chunk_sent_ts[i];
        if (sent_at > 0.0 && (now_sec - sent_at) >= rto && s.chunk_retransmit_cnt[i] < kMaxChunkRetxAttempts) {
            out_chunks[found++] = static_cast<int32_t>(i);
            s.chunk_sent_ts[i]  = now_sec; // Prevent duplicate re-queuing before next RTO
            ++s.chunk_retransmit_cnt[i];
        }
    }

    if (found > 0u) {
        const uint32_t reduced = (s.target_window * 3u) / 4u;
        s.target_window        = (std::max)(min_window_, reduced);
        s.ack_streak           = 0u;
        s.early_retransmit_cnt += found;
    }
    return found;
}

uint32_t TransferWindowController::CheckStallRetransmit(uintptr_t key,
                                                        int32_t   pending_count,
                                                        int32_t   in_flight,
                                                        int32_t   acked_total,
                                                        int32_t   total_chunks,
                                                        double    now_sec) noexcept {
    if (key == 0u || max_retransmits_ == 0u) return 0u;
    if (in_flight <= 0 || total_chunks <= 0 || acked_total >= total_chunks) {
        return 0u;
    }
    const int idx = FindSlot(key);
    if (idx < 0) return 0u;
    Slot& s = slots_[idx];
    if (pending_count > 0 && in_flight < static_cast<int32_t>(s.target_window)) {
        return 0u;
    }
    if (s.retransmit_rounds >= max_retransmits_) return 0u;
    if ((now_sec - s.last_progress_sec) < retransmit_sec_) return 0u;

    s.target_window     = (std::max)(min_window_, s.target_window / 2u);
    s.ack_streak        = 0u;
    s.last_progress_sec = now_sec;
    ++s.retransmit_rounds;
    return s.target_window;
}

double TransferWindowController::GetSlotMinRtt(uintptr_t key) const noexcept {
    const int idx = FindSlot(key);
    return (idx >= 0) ? slots_[idx].min_rtt_sec : 0.05;
}

double TransferWindowController::GetSlotSrtt(uintptr_t key) const noexcept {
    const int idx = FindSlot(key);
    return (idx >= 0) ? slots_[idx].srtt_sec : 0.05;
}

double TransferWindowController::GetSlotRttVar(uintptr_t key) const noexcept {
    const int idx = FindSlot(key);
    return (idx >= 0) ? slots_[idx].rttvar_sec : 0.025;
}

double TransferWindowController::GetSlotRto(uintptr_t key) const noexcept {
    const int idx = FindSlot(key);
    return (idx >= 0) ? ComputeSlotRto(slots_[idx]) : per_chunk_rto_min_sec_;
}

double TransferWindowController::GetSlotTokenBucket(uintptr_t key) const noexcept {
    const int idx = FindSlot(key);
    return (idx >= 0) ? slots_[idx].token_bucket : 0.0;
}

uint8_t TransferWindowController::GetSlotGainPhase(uintptr_t key) const noexcept {
    const int idx = FindSlot(key);
    return (idx >= 0) ? slots_[idx].gain_cycle_idx : 0u;
}

uint32_t TransferWindowController::ActiveCount() const noexcept {
    uint32_t cnt = 0u;
    for (const auto& s : slots_) {
        if (s.active) ++cnt;
    }
    return cnt;
}

// ============================================================================
// Live HOI4 CSendFileTransfer & CSteamNetwork Hooks (100% 0-RVA)
// ============================================================================

namespace {

// Verified field offsets of HOI4 CSendFileTransfer / CTransfer (audited fail-closed in hoi4_sigs.cpp)
constexpr size_t kOffAckedPtr       = 0x18u; // uint8_t* acked_flags
constexpr size_t kOffAckedCount     = 0x24u; // int32_t  acked_flags.size
constexpr size_t kOffPendingPtr     = 0x30u; // int32_t* pending_stack
constexpr size_t kOffPendingCap     = 0x38u; // int32_t  pending_stack.capacity
constexpr size_t kOffPendingCount   = 0x3Cu; // int32_t  pending_stack.size
constexpr size_t kOffChunksPtr      = 0x48u; // CPdxArray<uint8_t>* chunks (stride 0x18)
constexpr size_t kOffChunksCount    = 0x54u; // int32_t  chunks.size
constexpr size_t kOffAssembledData  = 0x60u; // CPdxArray<uint8_t> assembled_data (receiver)
constexpr size_t kOffInFlight       = 0x80u; // int32_t  in_flight_chunks
constexpr size_t kOffTotalChunks    = 0x84u; // int32_t  total_chunks
constexpr size_t kOffAckedTotal     = 0x88u; // int32_t  acked_total / received_count
constexpr size_t kOffSessionPtr     = 0x90u; // CSession*
constexpr size_t kOffTargetPlayerId = 0x98u; // int32_t  target_player_id
constexpr size_t kOffSessionReady   = 0x3Cu; // uint8_t  CSession::is_connected
constexpr size_t kChunkElemStride   = 0x18u; // sizeof(CPdxArray<uint8_t>)
constexpr size_t kSendChunkSize     = 0x50u; // sizeof(CSendChunk)
constexpr size_t kOffCmdFlag1A      = 0x1Au; // CSendChunk::bImmediate = 1

// Exact Clausewitz CPdxArray<uint8_t> layout (verified 0-RVA against StartTransfer & ReceiveChunk)
struct PdxByteArray {
    uint8_t* data;      // +0x00
    int32_t  capacity;  // +0x08
    int32_t  size;      // +0x0C
    void*    allocator; // +0x10 (vtable: [+0x08] Alloc(alloc, size, align), [+0x10] Free(alloc, ptr))
};
static_assert(sizeof(PdxByteArray) == 0x18u, "PdxByteArray must match Clausewitz CPdxArray<uint8_t> (0x18 B)");

using FnPdxAlloc = void*(__fastcall*)(void* allocator, size_t size, size_t align);
using FnPdxFree  = void(__fastcall*)(void* allocator, void* ptr);

bool g_zstd_recv_ready = false;

using FnSendPendingChunks = void(__fastcall*)(void* self);
using FnOnChunkReceived   = void(__fastcall*)(void* self, int32_t chunk_idx);
using FnStartTransfer     = void(__fastcall*)(void* self, const void* data_arr, uint8_t flush_session);
using FnTransferDtor      = void*(__fastcall*)(void* self, uint32_t flags);
using FnOpNew             = void*(__fastcall*)(size_t sz);
using FnSendChunkCtor     = void*(__fastcall*)(void* cmd, const void* chunk_blob, int32_t chunk_idx, void* xfer, int32_t target_id);
using FnPostCommand       = void(__fastcall*)(void* session, void* cmd, uint8_t flag);
using FnSteamSendPacket   = uint8_t(__fastcall*)(void* self, const void* peer, const void* data, int32_t len, uint8_t channel);

FnSendPendingChunks g_orig_send_chunks    = nullptr;
FnOnChunkReceived   g_orig_on_chunk_rx    = nullptr;
FnStartTransfer     g_orig_start_transfer = nullptr;
FnTransferDtor      g_orig_transfer_dtor  = nullptr;
FnSteamSendPacket   g_orig_steam_send     = nullptr;

FnOpNew             g_fn_op_new           = nullptr;
FnSendChunkCtor     g_fn_send_chunk_ctor  = nullptr;
FnPostCommand       g_fn_post_command     = nullptr;

MpAccelConfig            g_cfg{};
TransferWindowController g_ctrl{};
SRWLOCK                  g_ctrl_lock = SRWLOCK_INIT;
double                   g_qpc_to_sec = 0.0;
bool                     g_active = false;
uint32_t                 g_hooks_installed = 0u;

alignas(64) std::atomic<uint32_t> g_active_transfers{0};
alignas(64) std::atomic<uint64_t> g_transfers_started{0};
alignas(64) std::atomic<uint64_t> g_transfers_completed{0};
alignas(64) std::atomic<uint64_t> g_chunks_dispatched{0};
alignas(64) std::atomic<uint64_t> g_ack_refills{0};
alignas(64) std::atomic<uint64_t> g_timeout_retransmits{0};
alignas(64) std::atomic<uint64_t> g_early_retransmits{0};
alignas(64) std::atomic<uint64_t> g_rtt_backoffs{0};
alignas(64) std::atomic<uint64_t> g_backpressure_pauses{0};
alignas(64) std::atomic<uint64_t> g_pacing_defers{0};
alignas(64) std::atomic<uint64_t> g_steam_packets_sent{0};
alignas(64) std::atomic<uint64_t> g_zstd_compressed_xfers{0};
alignas(64) std::atomic<uint64_t> g_zstd_decompressed_xfers{0};
alignas(64) std::atomic<uint64_t> g_zstd_bytes_saved{0};

thread_local bool t_in_send_pump      = false;
thread_local bool t_send_backpressure = false;

struct SrwExGuard {
    SRWLOCK* lk;
    explicit SrwExGuard(SRWLOCK* l) noexcept : lk(l) { AcquireSRWLockExclusive(lk); }
    ~SrwExGuard() noexcept { ReleaseSRWLockExclusive(lk); }
    SrwExGuard(const SrwExGuard&) = delete;
    SrwExGuard& operator=(const SrwExGuard&) = delete;
};

inline void NotifyMpActivity() noexcept {
    if (g_cfg.mp_activity_cb) {
        g_cfg.mp_activity_cb();
    }
}

void EmitTransferTelemetry(const char* event_name, const TransferTelemetrySnapshot& snap) noexcept {
    if (!snap.valid) return;
    hoi4_telemetry::MpTransferEvent ev{};
    ev.ts_ms               = hoi4_telemetry::ElapsedMs(hoi4_frame::NowMs());
    ev.event               = event_name;
    ev.orig_bytes          = snap.orig_bytes;
    ev.wire_bytes          = snap.wire_bytes;
    ev.zstd_used           = snap.zstd_used;
    ev.duration_sec        = snap.duration_sec;
    ev.min_rtt_ms          = snap.min_rtt_ms;
    ev.srtt_ms             = snap.srtt_ms;
    ev.max_window          = snap.max_window;
    ev.rtt_backoffs        = snap.rtt_backoffs;
    ev.early_retransmits   = snap.early_retransmits;
    ev.backpressure_pauses = snap.backpressure_pauses;
    hoi4_telemetry::EmitMpTransferEvent(ev);
}

void PumpPendingChunks(void* self) {
    if (!self || t_in_send_pump) return;
    t_in_send_pump = true;

    auto* base = reinterpret_cast<uint8_t*>(self);
    const int32_t total_chunks = *reinterpret_cast<const int32_t*>(base + kOffTotalChunks);
    const int32_t acked_total  = *reinterpret_cast<const int32_t*>(base + kOffAckedTotal);
    if (total_chunks <= 0 || acked_total >= total_chunks) {
        t_in_send_pump = false;
        return;
    }

    auto* session = *reinterpret_cast<uint8_t* const*>(base + kOffSessionPtr);
    if (!session || session[kOffSessionReady] == 0u) {
        t_in_send_pump = false;
        return;
    }

    auto* in_flight_ptr = reinterpret_cast<int32_t*>(base + kOffInFlight);
    auto* pend_cnt_ptr  = reinterpret_cast<int32_t*>(base + kOffPendingCount);
    auto* pend_ptr      = *reinterpret_cast<int32_t* const*>(base + kOffPendingPtr);
    const int32_t pend_cap   = *reinterpret_cast<const int32_t*>(base + kOffPendingCap);
    const auto* acked_ptr    = *reinterpret_cast<const uint8_t* const*>(base + kOffAckedPtr);
    const int32_t acked_cnt  = *reinterpret_cast<const int32_t*>(base + kOffAckedCount);
    const auto* chunks_ptr   = *reinterpret_cast<const uint8_t* const*>(base + kOffChunksPtr);
    const int32_t chunks_cnt = *reinterpret_cast<const int32_t*>(base + kOffChunksCount);
    const int32_t target_id  = *reinterpret_cast<const int32_t*>(base + kOffTargetPlayerId);

    if (!pend_ptr || !acked_ptr || !chunks_ptr || acked_cnt <= 0 || chunks_cnt <= 0) {
        t_in_send_pump = false;
        return;
    }

    if (*in_flight_ptr < 0) {
        *in_flight_ptr = 0;
    }

    const double now = ckit::mp::NowSec(g_qpc_to_sec);
    const uintptr_t key = reinterpret_cast<uintptr_t>(self);

    int32_t  early_chunks[TransferWindowController::kMaxEarlyRetxPerPump]{};
    uint32_t early_cnt      = 0u;
    uint32_t requeue_budget = 0u;
    uint32_t target_win     = TransferWindowController::kVanillaMinWindow;
    {
        SrwExGuard g(&g_ctrl_lock);
        target_win = g_ctrl.GetTargetWindow(key, total_chunks, now);
        if (g_cfg.per_chunk_rto_enable && *in_flight_ptr > 0) {
            early_cnt = g_ctrl.CollectEarlyRetransmits(
                key, acked_ptr, acked_cnt, now, early_chunks, TransferWindowController::kMaxEarlyRetxPerPump);
            if (early_cnt > 0u) {
                target_win = g_ctrl.GetTargetWindow(key, total_chunks, now);
            }
        }
        if (early_cnt == 0u && *in_flight_ptr > 0 &&
            (*pend_cnt_ptr <= 0 || *in_flight_ptr >= static_cast<int32_t>(target_win))) {
            requeue_budget = g_ctrl.CheckStallRetransmit(
                key, *pend_cnt_ptr, *in_flight_ptr, acked_total, total_chunks, now);
            if (requeue_budget > 0u) {
                target_win = g_ctrl.GetTargetWindow(key, total_chunks, now);
            }
        }
        g_active_transfers.store(g_ctrl.ActiveCount(), std::memory_order_relaxed);
    }

    // Priority LIFO injection for per-chunk selective early retransmission
    if (early_cnt > 0u && pend_cap > 0) {
        int32_t pushed = 0;
        for (uint32_t k = 0u; k < early_cnt && *pend_cnt_ptr < pend_cap; ++k) {
            const int32_t cid = early_chunks[k];
            if (cid >= 0 && cid < acked_cnt && cid < chunks_cnt && acked_ptr[cid] == 0u) {
                pend_ptr[*pend_cnt_ptr] = cid;
                ++(*pend_cnt_ptr);
                ++pushed;
            }
        }
        if (pushed > 0) {
            const int32_t new_flt = *in_flight_ptr - pushed;
            *in_flight_ptr = (new_flt > 0) ? new_flt : 0;
            g_early_retransmits.fetch_add(static_cast<uint64_t>(pushed), std::memory_order_relaxed);
        }
    }

    if (requeue_budget > 0u && pend_cap > 0) {
        const int32_t max_scan = (std::min)({total_chunks, acked_cnt, chunks_cnt});
        const int32_t cur_pend = (*pend_cnt_ptr > 0) ? (std::min)(*pend_cnt_ptr, pend_cap) : 0;
        const int32_t pend_room = pend_cap - cur_pend;
        const int32_t max_push = (std::min)(static_cast<int32_t>(requeue_budget), pend_room);
        std::vector<uint8_t> in_pend;
        if (cur_pend > 0 && max_scan > 0) {
            in_pend.assign(static_cast<size_t>(max_scan), 0u);
            for (int32_t j = 0; j < cur_pend; ++j) {
                const int32_t cid = pend_ptr[j];
                if (cid >= 0 && cid < max_scan) in_pend[static_cast<size_t>(cid)] = 1u;
            }
        }
        int32_t pushed = 0;
        for (int32_t i = max_scan - 1; i >= 0 && pushed < max_push; --i) {
            if (acked_ptr[i] == 0u && (in_pend.empty() || in_pend[static_cast<size_t>(i)] == 0u)) {
                pend_ptr[cur_pend + pushed] = i;
                ++pushed;
            }
        }
        if (pushed > 0) {
            *pend_cnt_ptr = cur_pend + pushed;
            const int32_t new_flt = *in_flight_ptr - pushed;
            *in_flight_ptr = (new_flt > 0) ? new_flt : 0;
            g_timeout_retransmits.fetch_add(1u, std::memory_order_relaxed);
        } else if (cur_pend > 0 && *in_flight_ptr >= static_cast<int32_t>(target_win)) {
            const int32_t new_flt = *in_flight_ptr - static_cast<int32_t>(requeue_budget);
            *in_flight_ptr = (new_flt > 0) ? new_flt : 0;
            g_timeout_retransmits.fetch_add(1u, std::memory_order_relaxed);
        }
    }

    const int32_t  win_cap    = static_cast<int32_t>(target_win);
    const int32_t  win_room   = (win_cap > *in_flight_ptr) ? (win_cap - *in_flight_ptr) : 0;
    const int32_t  pend_avail = (*pend_cnt_ptr > 0) ? *pend_cnt_ptr : 0;
    const uint32_t desired    = static_cast<uint32_t>((std::min)(win_room, pend_avail));
    uint32_t dispatch_budget  = desired;
    if (desired > 0u) {
        SrwExGuard g(&g_ctrl_lock);
        dispatch_budget = g_ctrl.AcquirePacingBudget(key, *in_flight_ptr, desired, now);
        if (dispatch_budget < desired) {
            g_pacing_defers.fetch_add(1u, std::memory_order_relaxed);
        }
    }

    bool sent_any = false;
    uint32_t dispatched_this_pump = 0u;
    while (dispatched_this_pump < dispatch_budget && *in_flight_ptr < win_cap && *pend_cnt_ptr > 0) {
        const int32_t top_idx   = *pend_cnt_ptr - 1;
        const int32_t chunk_idx = pend_ptr[top_idx];
        *pend_cnt_ptr = top_idx;

        if (chunk_idx < 0 || chunk_idx >= acked_cnt || chunk_idx >= chunks_cnt) {
            continue;
        }
        if (acked_ptr[chunk_idx] != 0u) {
            continue;
        }

        void* cmd = g_fn_op_new(kSendChunkSize);
        if (!cmd) {
            pend_ptr[*pend_cnt_ptr] = chunk_idx;
            *pend_cnt_ptr = top_idx + 1;
            break;
        }

        const void* chunk_blob = chunks_ptr + static_cast<size_t>(chunk_idx) * kChunkElemStride;
        void* constructed = g_fn_send_chunk_ctor(cmd, chunk_blob, chunk_idx, self, target_id);
        if (!constructed) constructed = cmd;
        reinterpret_cast<uint8_t*>(constructed)[kOffCmdFlag1A] = 1u;

        ++(*in_flight_ptr);
        ++dispatched_this_pump;
        {
            SrwExGuard g(&g_ctrl_lock);
            g_ctrl.OnChunkDispatched(key, chunk_idx, ckit::mp::NowSec(g_qpc_to_sec));
        }
        t_send_backpressure = false;
        g_fn_post_command(session, constructed, 0u);
        sent_any = true;
        g_chunks_dispatched.fetch_add(1u, std::memory_order_relaxed);

        if (t_send_backpressure) {
            {
                SrwExGuard g(&g_ctrl_lock);
                g_ctrl.OnBackpressure(key, now);
            }
            g_backpressure_pauses.fetch_add(1u, std::memory_order_relaxed);
            break;
        }
    }

    if (sent_any) {
        NotifyMpActivity();
    }

    t_in_send_pump = false;
}

void __fastcall DetourSendPendingChunks(void* self) {
    PumpPendingChunks(self);
}

void __fastcall DetourOnChunkReceived(void* self, int32_t chunk_idx) {
    const auto* base = reinterpret_cast<const uint8_t*>(self);
    const int32_t before = base ? *reinterpret_cast<const int32_t*>(base + kOffAckedTotal) : 0;
    g_orig_on_chunk_rx(self, chunk_idx);
    if (!self) return;

    const int32_t acked_total = *reinterpret_cast<const int32_t*>(base + kOffAckedTotal);
    if (acked_total <= before) return;
    NotifyMpActivity();

    const int32_t total_chunks = *reinterpret_cast<const int32_t*>(base + kOffTotalChunks);
    const int32_t pend_cnt     = *reinterpret_cast<const int32_t*>(base + kOffPendingCount);
    const int32_t in_flight    = *reinterpret_cast<const int32_t*>(base + kOffInFlight);

    bool completed = false;
    bool rtt_backoff = false;
    TransferTelemetrySnapshot snap{};
    uint32_t target_win = TransferWindowController::kVanillaMinWindow;
    {
        SrwExGuard g(&g_ctrl_lock);
        target_win = g_ctrl.OnAckProgress(
            reinterpret_cast<uintptr_t>(self), acked_total, total_chunks, ckit::mp::NowSec(g_qpc_to_sec),
            completed, chunk_idx, &rtt_backoff, &snap);
        g_active_transfers.store(g_ctrl.ActiveCount(), std::memory_order_relaxed);
    }
    if (rtt_backoff) {
        g_rtt_backoffs.fetch_add(1u, std::memory_order_relaxed);
    }
    if (completed) {
        g_transfers_completed.fetch_add(1u, std::memory_order_relaxed);
        EmitTransferTelemetry("completed", snap);
        return;
    }

    if (g_cfg.immediate_ack_refill && pend_cnt > 0 && in_flight < static_cast<int32_t>(target_win)) {
        g_ack_refills.fetch_add(1u, std::memory_order_relaxed);
        PumpPendingChunks(self);
    }
}

void __fastcall DetourStartTransfer(void* self, const void* data_arr, uint8_t flush_session) {
    uint64_t orig_bytes = 0u;
    uint64_t wire_bytes = 0u;
    bool     zstd_used  = false;
    std::vector<uint8_t> compressed_wire;
    PdxByteArray         compressed_arr{};
    const void*          pass_arr = data_arr;

    if (data_arr) {
        const auto* orig_arr = reinterpret_cast<const PdxByteArray*>(data_arr);
        if (orig_arr->size > 0) {
            orig_bytes = static_cast<uint64_t>(orig_arr->size);
            wire_bytes = orig_bytes;
            if (g_cfg.zstd_payload && g_zstd_recv_ready && orig_arr->data &&
                CompressPayloadHpaz(orig_arr->data, static_cast<size_t>(orig_arr->size),
                                    g_cfg.zstd_level, compressed_wire, true)) {
                compressed_arr.data      = compressed_wire.data();
                compressed_arr.capacity  = static_cast<int32_t>(compressed_wire.size());
                compressed_arr.size      = static_cast<int32_t>(compressed_wire.size());
                compressed_arr.allocator = orig_arr->allocator;
                pass_arr                 = &compressed_arr;
                wire_bytes               = static_cast<uint64_t>(compressed_wire.size());
                zstd_used                = true;
                g_zstd_compressed_xfers.fetch_add(1u, std::memory_order_relaxed);
                if (orig_bytes > wire_bytes) {
                    g_zstd_bytes_saved.fetch_add(orig_bytes - wire_bytes, std::memory_order_relaxed);
                }
            }
        }
    }

    g_orig_start_transfer(self, pass_arr, flush_session);
    if (!self) return;

    const auto* base = reinterpret_cast<const uint8_t*>(self);
    const int32_t total_chunks = *reinterpret_cast<const int32_t*>(base + kOffTotalChunks);
    if (total_chunks > 0) {
        if (orig_bytes == 0u) orig_bytes = static_cast<uint64_t>(total_chunks) * 16384ULL;
        if (wire_bytes == 0u) wire_bytes = orig_bytes;
        {
            SrwExGuard g(&g_ctrl_lock);
            g_ctrl.OnStart(reinterpret_cast<uintptr_t>(self), total_chunks, ckit::mp::NowSec(g_qpc_to_sec),
                           orig_bytes, wire_bytes, zstd_used);
            g_active_transfers.store(g_ctrl.ActiveCount(), std::memory_order_relaxed);
        }
        g_transfers_started.fetch_add(1u, std::memory_order_relaxed);
        NotifyMpActivity();
    }
}

void* __fastcall DetourTransferDtor(void* self, uint32_t flags) {
    TransferTelemetrySnapshot aborted_snap{};
    bool was_active = false;
    if (self) {
        SrwExGuard g(&g_ctrl_lock);
        was_active = g_ctrl.OnDestroyed(reinterpret_cast<uintptr_t>(self), ckit::mp::NowSec(g_qpc_to_sec), &aborted_snap);
        g_active_transfers.store(g_ctrl.ActiveCount(), std::memory_order_relaxed);
    }
    if (was_active && aborted_snap.valid) {
        EmitTransferTelemetry("aborted", aborted_snap);
    }
    return g_orig_transfer_dtor(self, flags);
}

uint8_t __fastcall DetourSteamSendPacket(void* self,
                                         const void* peer,
                                         const void* data,
                                         int32_t len,
                                         uint8_t channel) {
    const uint8_t ok = g_orig_steam_send(self, peer, data, len, channel);
    g_steam_packets_sent.fetch_add(1u, std::memory_order_relaxed);
    if (ok == 0u) {
        t_send_backpressure = true;
    }
    if (g_active_transfers.load(std::memory_order_relaxed) > 0u) {
        NotifyMpActivity();
    }
    return ok;
}

} // namespace

bool InitMpAccel(uintptr_t host_base, const MpAccelConfig& cfg) {
    g_cfg = cfg;
    g_active = false;
    g_hooks_installed = 0u;
    if (!cfg.enabled || !host_base) return false;

    g_qpc_to_sec = ckit::mp::QpcSecondsPerTick();

    {
        SrwExGuard g(&g_ctrl_lock);
        g_ctrl.Configure(cfg);
        g_ctrl.Reset();
    }

    const auto& s = hoi4_sigs::g_sigs;
    if (!s.rva_mp_send_chunks || s.near_mp_send_chunks < 5 ||
        !s.rva_mp_on_chunk_rx || s.near_mp_on_chunk_rx < 5 ||
        !s.rva_mp_op_new || !s.rva_mp_send_chunk_ctor || !s.rva_mp_post_command) {
        return false;
    }

    g_fn_op_new          = reinterpret_cast<FnOpNew>(host_base + s.rva_mp_op_new);
    g_fn_send_chunk_ctor = reinterpret_cast<FnSendChunkCtor>(host_base + s.rva_mp_send_chunk_ctor);
    g_fn_post_command    = reinterpret_cast<FnPostCommand>(host_base + s.rva_mp_post_command);

    auto install_hook = [&](const char* name, uint32_t rva, uint8_t near_len, void* detour, void** orig_out) -> bool {
        if (!rva || near_len < 5) return false;
        const uintptr_t addr = host_base + rva;
        const size_t abs_len = sig_x64::AutoComputeNearLen(reinterpret_cast<const uint8_t*>(addr), 24, 14);
        if (!eng::patch::InstallInlineAuto(name, addr, near_len, abs_len ? abs_len : 14, detour, orig_out)) {
            return false;
        }
        ++g_hooks_installed;
        return true;
    };

    if (!install_hook("HOI4_MpSendPendingChunks", s.rva_mp_send_chunks, s.near_mp_send_chunks,
                      reinterpret_cast<void*>(&DetourSendPendingChunks),
                      reinterpret_cast<void**>(&g_orig_send_chunks))) {
        return false;
    }

    (void)install_hook("HOI4_MpOnChunkReceived", s.rva_mp_on_chunk_rx, s.near_mp_on_chunk_rx,
                       reinterpret_cast<void*>(&DetourOnChunkReceived),
                       reinterpret_cast<void**>(&g_orig_on_chunk_rx));

    if (s.rva_mp_start_transfer && s.near_mp_start_transfer >= 5) {
        (void)install_hook("HOI4_MpStartTransfer", s.rva_mp_start_transfer, s.near_mp_start_transfer,
                           reinterpret_cast<void*>(&DetourStartTransfer),
                           reinterpret_cast<void**>(&g_orig_start_transfer));
    }

    if (s.rva_mp_transfer_dtor && s.near_mp_transfer_dtor >= 5) {
        (void)install_hook("HOI4_MpTransferDtor", s.rva_mp_transfer_dtor, s.near_mp_transfer_dtor,
                           reinterpret_cast<void*>(&DetourTransferDtor),
                           reinterpret_cast<void**>(&g_orig_transfer_dtor));
    }

    if (s.rva_mp_steam_send_pkt && s.near_mp_steam_send_pkt >= 5) {
        (void)install_hook("HOI4_MpSteamSendPacket", s.rva_mp_steam_send_pkt, s.near_mp_steam_send_pkt,
                           reinterpret_cast<void*>(&DetourSteamSendPacket),
                           reinterpret_cast<void**>(&g_orig_steam_send));
    }

    g_zstd_recv_ready = s.mp_recv_zstd_verified;
    g_active = true;
    return true;
}

void ShutdownMpAccel() {
    SrwExGuard g(&g_ctrl_lock);
    g_ctrl.Reset();
    g_active_transfers.store(0u, std::memory_order_relaxed);
    g_zstd_recv_ready = false;
}

MpAccelStats GetMpAccelStats() {
    MpAccelStats st{};
    st.active                  = g_active;
    st.hooks_installed         = g_hooks_installed;
    st.transfers_started       = g_transfers_started.load(std::memory_order_relaxed);
    st.transfers_completed     = g_transfers_completed.load(std::memory_order_relaxed);
    st.chunks_dispatched       = g_chunks_dispatched.load(std::memory_order_relaxed);
    st.ack_immediate_refills   = g_ack_refills.load(std::memory_order_relaxed);
    st.timeout_retransmits     = g_timeout_retransmits.load(std::memory_order_relaxed);
    st.early_retransmits       = g_early_retransmits.load(std::memory_order_relaxed);
    st.rtt_backoffs            = g_rtt_backoffs.load(std::memory_order_relaxed);
    st.backpressure_pauses     = g_backpressure_pauses.load(std::memory_order_relaxed);
    st.pacing_defers           = g_pacing_defers.load(std::memory_order_relaxed);
    st.steam_packets_sent      = g_steam_packets_sent.load(std::memory_order_relaxed);
    st.zstd_compressed_xfers   = g_zstd_compressed_xfers.load(std::memory_order_relaxed);
    st.zstd_decompressed_xfers = g_zstd_decompressed_xfers.load(std::memory_order_relaxed);
    st.zstd_bytes_saved        = g_zstd_bytes_saved.load(std::memory_order_relaxed);
    {
        SrwExGuard g(&g_ctrl_lock);
        st.active_transfers      = g_ctrl.ActiveCount();
        st.configured_max_window = g_ctrl.MaxWindow();
    }
    return st;
}

// ============================================================================
// Phase 3b: Transparent HPAZ + Zstd Payload Codec & Receive Completion Hook
// ============================================================================

bool CompressPayloadHpaz(const uint8_t*        src,
                         size_t                src_size,
                         int32_t               level,
                         std::vector<uint8_t>& out_wire,
                         bool                  enforce_min_size) noexcept {
    out_wire.clear();
    if (!src || src_size == 0u || src_size > static_cast<size_t>(kHpazMaxOrigBytes)) {
        return false;
    }
    if (enforce_min_size && src_size < kHpazMinCompressBytes) {
        return false;
    }

    const int32_t eff_level = std::clamp(level, 1, 19);
    const size_t  bound     = ZSTD_compressBound(src_size);
    if (ZSTD_isError(bound)) return false;

    try {
        out_wire.resize(sizeof(HpazHeader) + bound);
    } catch (...) {
        out_wire.clear();
        return false;
    }

    ZSTD_CCtx* cctx = ZSTD_createCCtx();
    if (!cctx) {
        out_wire.clear();
        return false;
    }
    (void)ZSTD_CCtx_setParameter(cctx, ZSTD_c_compressionLevel, eff_level);
    if (src_size >= 262144u) {
        (void)ZSTD_CCtx_setParameter(cctx, ZSTD_c_nbWorkers, 2);
    }
    (void)ZSTD_CCtx_setParameter(cctx, ZSTD_c_contentSizeFlag, 1);

    const size_t csize = ZSTD_compress2(
        cctx,
        out_wire.data() + sizeof(HpazHeader),
        bound,
        src,
        src_size);
    ZSTD_freeCCtx(cctx);

    if (ZSTD_isError(csize)) {
        out_wire.clear();
        return false;
    }

    const size_t total_wire = sizeof(HpazHeader) + csize;
    // Only use compressed frame when it saves at least 5% over raw payload.
    if (total_wire * 100u >= src_size * 95u) {
        out_wire.clear();
        return false;
    }

    HpazHeader hdr{};
    hdr.magic[0]   = 'H';
    hdr.magic[1]   = 'P';
    hdr.magic[2]   = 'A';
    hdr.magic[3]   = 'Z';
    hdr.version    = 1u;
    hdr.flags      = 0x01u; // zstd_frame
    hdr.reserved   = 0u;
    hdr.orig_size  = static_cast<uint32_t>(src_size);
    hdr.orig_crc32 = ckit::zng::BridgeCrc32(0u, src, static_cast<uint32_t>(src_size));
    std::memcpy(out_wire.data(), &hdr, sizeof(HpazHeader));
    out_wire.resize(total_wire);
    return true;
}

HpazDecodeResult DecompressPayloadHpaz(const uint8_t*        wire,
                                       size_t                wire_size,
                                       std::vector<uint8_t>& out_orig) noexcept {
    out_orig.clear();
    if (!wire || wire_size < 4u) {
        return HpazDecodeResult::NotHpaz;
    }
    if (wire[0] != 'H' || wire[1] != 'P' || wire[2] != 'A' || wire[3] != 'Z') {
        return HpazDecodeResult::NotHpaz;
    }
    if (wire_size <= sizeof(HpazHeader)) {
        return HpazDecodeResult::CorruptError;
    }

    HpazHeader hdr{};
    std::memcpy(&hdr, wire, sizeof(HpazHeader));
    if (hdr.version != 1u || (hdr.flags & 0x01u) == 0u || hdr.reserved != 0u ||
        hdr.orig_size == 0u || hdr.orig_size > kHpazMaxOrigBytes) {
        return HpazDecodeResult::CorruptError;
    }

    const uint8_t* const zsrc = wire + sizeof(HpazHeader);
    const size_t         zlen = wire_size - sizeof(HpazHeader);
    const unsigned long long frame_sz = ZSTD_getFrameContentSize(zsrc, zlen);
    if (frame_sz == ZSTD_CONTENTSIZE_ERROR) {
        return HpazDecodeResult::CorruptError;
    }
    if (frame_sz != ZSTD_CONTENTSIZE_UNKNOWN && frame_sz != static_cast<unsigned long long>(hdr.orig_size)) {
        return HpazDecodeResult::CorruptError;
    }

    try {
        out_orig.resize(hdr.orig_size);
    } catch (...) {
        out_orig.clear();
        return HpazDecodeResult::CorruptError;
    }

    const size_t dsize = ZSTD_decompress(out_orig.data(), hdr.orig_size, zsrc, zlen);
    if (ZSTD_isError(dsize) || dsize != static_cast<size_t>(hdr.orig_size)) {
        out_orig.clear();
        return HpazDecodeResult::CorruptError;
    }

    const uint32_t crc = ckit::zng::BridgeCrc32(0u, out_orig.data(), hdr.orig_size);
    if (crc != hdr.orig_crc32) {
        out_orig.clear();
        return HpazDecodeResult::CorruptError;
    }

    return HpazDecodeResult::Decompressed;
}

namespace {

HpazDecodeResult ProcessAssembledTransferImpl(void* xfer) noexcept {
    if (!xfer) return HpazDecodeResult::NotHpaz;
    auto* base = reinterpret_cast<uint8_t*>(xfer);
    const int32_t total_chunks = *reinterpret_cast<const int32_t*>(base + kOffTotalChunks);
    const int32_t rx_count     = *reinterpret_cast<const int32_t*>(base + kOffAckedTotal);
    if (total_chunks <= 0 || rx_count < total_chunks) {
        return HpazDecodeResult::NotHpaz;
    }

    auto* assembled = reinterpret_cast<PdxByteArray*>(base + kOffAssembledData);
    if (!assembled->data || assembled->size < static_cast<int32_t>(sizeof(HpazHeader)) || !assembled->allocator) {
        return HpazDecodeResult::NotHpaz;
    }

    // Fast 4-byte magic check: vanilla payloads return immediately in ~2 cycles.
    if (assembled->data[0] != 'H' || assembled->data[1] != 'P' ||
        assembled->data[2] != 'A' || assembled->data[3] != 'Z') {
        return HpazDecodeResult::NotHpaz;
    }

    const size_t wire_size = static_cast<size_t>(assembled->size);
    std::vector<uint8_t> orig_buf;
    const HpazDecodeResult res = DecompressPayloadHpaz(assembled->data, wire_size, orig_buf);
    if (res != HpazDecodeResult::Decompressed) {
        // Fail-closed: zero out corrupt payload size so the game never parses truncated/corrupted bytes.
        assembled->size = 0;
        return HpazDecodeResult::CorruptError;
    }

    auto* const* alloc_vtbl = *reinterpret_cast<void* const* const*>(assembled->allocator);
    if (!alloc_vtbl || !alloc_vtbl[1] || !alloc_vtbl[2]) {
        assembled->size = 0;
        return HpazDecodeResult::CorruptError;
    }
    const auto fn_alloc = reinterpret_cast<FnPdxAlloc>(alloc_vtbl[1]); // vtable +0x08
    const auto fn_free  = reinterpret_cast<FnPdxFree>(alloc_vtbl[2]);  // vtable +0x10

    void* new_mem = fn_alloc(assembled->allocator, orig_buf.size(), 1u);
    if (!new_mem) {
        assembled->size = 0;
        return HpazDecodeResult::CorruptError;
    }

    std::memcpy(new_mem, orig_buf.data(), orig_buf.size());
    uint8_t* const old_mem = assembled->data;
    assembled->data        = reinterpret_cast<uint8_t*>(new_mem);
    assembled->capacity    = static_cast<int32_t>(orig_buf.size());
    assembled->size        = static_cast<int32_t>(orig_buf.size());
    fn_free(assembled->allocator, old_mem);

    g_zstd_decompressed_xfers.fetch_add(1u, std::memory_order_relaxed);
    if (orig_buf.size() > wire_size) {
        g_zstd_bytes_saved.fetch_add(static_cast<uint64_t>(orig_buf.size() - wire_size),
                                     std::memory_order_relaxed);
    }
    return HpazDecodeResult::Decompressed;
}

} // namespace

void OnTransferReceiveChunkPost(void* xfer) noexcept {
    if (!g_zstd_recv_ready || !xfer) return;
    (void)ProcessAssembledTransferImpl(xfer);
}

HpazDecodeResult ProcessAssembledTransferForTest(void* xfer) noexcept {
    return ProcessAssembledTransferImpl(xfer);
}

} // namespace hoi4_mp
