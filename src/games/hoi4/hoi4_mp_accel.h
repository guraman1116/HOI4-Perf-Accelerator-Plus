#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace hoi4_mp {

using MpActivityCallback = void(*)() noexcept;

struct MpAccelConfig {
    bool               enabled                  = true;
    uint32_t           congestion_profile       = 0u;    // 0 = standard, 1 = congested_safe
    uint32_t           max_in_flight_chunks     = 48u;   // 48 * 16 KB = 768 KB raw (~1.0 MB wire)
    uint32_t           init_in_flight_chunks    = 32u;   // initial cwnd
    uint32_t           init_burst_chunks        = 8u;    // initial token bucket burst cap
    uint32_t           min_in_flight_chunks     = 8u;    // floor down to 4 (64 KB) for congested links
    bool               immediate_ack_refill     = true;
    bool               bbr_pacing               = true;
    bool               rtt_backoff_enable       = true;  // Delay-Based Backoff on RTT inflation
    uint32_t           rtt_inflate_ratio_pct    = 150u;  // srtt > min_rtt * (ratio/100) + margin
    uint32_t           rtt_inflate_margin_ms    = 30u;
    bool               per_chunk_rto_enable     = true;  // Selective per-chunk early retransmit
    double             per_chunk_rto_min_sec    = 2.5;
    double             per_chunk_rto_max_sec    = 8.0;
    double             retransmit_timeout_sec   = 10.0;  // Whole-transfer stall fallback timeout
    uint32_t           max_retransmit_rounds    = 8u;
    bool               zstd_payload             = false; // Phase 3b: transparent HPAZ Zstd compression
    int32_t            zstd_level               = 3;
    MpActivityCallback mp_activity_cb           = nullptr;
};

struct MpAccelStats {
    bool     active                = false;
    uint32_t hooks_installed       = 0;
    uint32_t active_transfers      = 0;
    uint32_t configured_max_window = 0;
    uint64_t transfers_started     = 0;
    uint64_t transfers_completed   = 0;
    uint64_t chunks_dispatched     = 0;
    uint64_t ack_immediate_refills = 0;
    uint64_t timeout_retransmits   = 0;
    uint64_t early_retransmits     = 0;
    uint64_t rtt_backoffs          = 0;
    uint64_t backpressure_pauses   = 0;
    uint64_t pacing_defers         = 0;
    uint64_t steam_packets_sent    = 0;
    uint64_t zstd_compressed_xfers = 0;
    uint64_t zstd_decompressed_xfers = 0;
    uint64_t zstd_bytes_saved      = 0;
};

struct TransferTelemetrySnapshot {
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
    bool     valid               = false;
};

class TransferWindowController {
public:
    static constexpr size_t   kMaxSlots              = 64u;
    static constexpr size_t   kRttRingSize           = 64u;
    static constexpr size_t   kRttRingMask           = kRttRingSize - 1u;
    static constexpr uint32_t kHardMinWindow         = 4u;
    static constexpr uint32_t kVanillaMinWindow      = 8u;
    static constexpr uint32_t kHardMaxWindow         = 128u;
    static constexpr uint32_t kMaxEarlyRetxPerPump   = 4u;
    static constexpr uint8_t  kMaxChunkRetxAttempts  = 6u;
    static constexpr double   kRtoScanCooldownSec    = 0.25;
    static constexpr double   kProbeBwGains[8]       = { 1.25, 0.75, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0 };

    struct Slot {
        uintptr_t key                  = 0;
        int32_t   total_chunks         = 0;
        uint32_t  target_window        = kVanillaMinWindow;
        uint32_t  peak_window          = kVanillaMinWindow;
        uint32_t  ack_streak           = 0;
        uint32_t  backpressure_streak  = 0;
        uint32_t  retransmit_rounds    = 0;
        uint32_t  rtt_inflate_streak   = 0;
        uint32_t  rtt_backoff_count    = 0;
        uint32_t  early_retransmit_cnt = 0;
        uint32_t  backpressure_cnt     = 0;
        double    start_sec            = 0.0;
        double    last_progress_sec    = 0.0;
        int32_t   last_acked_total     = 0;
        double    last_ack_sec         = 0.0;
        double    last_dispatch_sec    = 0.0;
        double    min_rtt_sec          = 0.05;
        double    min_rtt_stamp_sec    = 0.0;
        double    srtt_sec             = 0.0;
        double    rttvar_sec           = 0.0;
        double    last_rtt_backoff_sec = -100.0;
        double    last_rto_scan_sec    = -100.0;
        double    btl_bw_cps           = 0.0;
        double    token_bucket         = 0.0;
        double    last_refill_sec      = 0.0;
        double    gain_cycle_stamp_sec = 0.0;
        double    send_ts[kRttRingSize]{};
        int32_t   send_chunk_id[kRttRingSize]{};
        std::vector<double>  chunk_sent_ts;
        std::vector<uint8_t> chunk_retransmit_cnt;
        uint64_t  orig_bytes           = 0;
        uint64_t  wire_bytes           = 0;
        uint8_t   gain_cycle_idx       = 0u;
        bool      has_rtt_sample       = false;
        bool      zstd_used            = false;
        bool      active               = false;

        void ReleaseDynamic() noexcept {
            chunk_sent_ts.clear();
            chunk_sent_ts.shrink_to_fit();
            chunk_retransmit_cnt.clear();
            chunk_retransmit_cnt.shrink_to_fit();
        }
    };

    void Configure(const MpAccelConfig& cfg) noexcept;
    void Reset() noexcept;

    uint32_t OnStart(uintptr_t key,
                     int32_t   total_chunks,
                     double    now_sec,
                     uint64_t  orig_bytes = 0u,
                     uint64_t  wire_bytes = 0u,
                     bool      zstd_used  = false) noexcept;

    bool     OnDestroyed(uintptr_t key, double now_sec = 0.0, TransferTelemetrySnapshot* out_snap = nullptr) noexcept;
    uint32_t GetTargetWindow(uintptr_t key, int32_t total_chunks, double now_sec) noexcept;

    void OnChunkDispatched(uintptr_t key, int32_t chunk_idx, double now_sec) noexcept;

    uint32_t OnAckProgress(uintptr_t key,
                           int32_t   acked_total,
                           int32_t   total_chunks,
                           double    now_sec,
                           bool&     out_completed,
                           int32_t   acked_chunk_idx = -1,
                           bool*     out_rtt_backoff = nullptr,
                           TransferTelemetrySnapshot* out_snap = nullptr) noexcept;

    uint32_t OnBackpressure(uintptr_t key, double now_sec) noexcept;

    uint32_t AcquirePacingBudget(uintptr_t key,
                                 int32_t   in_flight,
                                 uint32_t  desired_chunks,
                                 double    now_sec) noexcept;

    // Per-chunk selective early RTO retransmission (max 4 chunks/pump, 250ms scan cooldown).
    uint32_t CollectEarlyRetransmits(uintptr_t      key,
                                     const uint8_t* acked_flags,
                                     int32_t        acked_count,
                                     double         now_sec,
                                     int32_t*       out_chunks,
                                     uint32_t       max_out = kMaxEarlyRetxPerPump) noexcept;

    uint32_t CheckStallRetransmit(uintptr_t key,
                                  int32_t   pending_count,
                                  int32_t   in_flight,
                                  int32_t   acked_total,
                                  int32_t   total_chunks,
                                  double    now_sec) noexcept;

    double   GetSlotMinRtt(uintptr_t key) const noexcept;
    double   GetSlotSrtt(uintptr_t key) const noexcept;
    double   GetSlotRttVar(uintptr_t key) const noexcept;
    double   GetSlotRto(uintptr_t key) const noexcept;
    double   GetSlotTokenBucket(uintptr_t key) const noexcept;
    uint8_t  GetSlotGainPhase(uintptr_t key) const noexcept;
    uint32_t ActiveCount() const noexcept;
    uint32_t MaxWindow() const noexcept { return max_window_; }
    uint32_t MinWindow() const noexcept { return min_window_; }

private:
    int FindSlot(uintptr_t key) const noexcept;
    int AcquireSlot(uintptr_t key, int32_t total_chunks, double now_sec) noexcept;
    void EnsureChunkTracking(Slot& s, int32_t total_chunks) noexcept;
    TransferTelemetrySnapshot MakeSnapshot(const Slot& s, double now_sec) const noexcept;
    double ComputeSlotRto(const Slot& s) const noexcept;

    uint32_t max_window_             = 48u;
    uint32_t min_window_             = kVanillaMinWindow;
    uint32_t init_window_            = 32u;
    uint32_t init_burst_             = 8u;
    bool     bbr_pacing_             = true;
    bool     rtt_backoff_enable_     = true;
    uint32_t rtt_inflate_ratio_pct_  = 150u;
    uint32_t rtt_inflate_margin_ms_  = 30u;
    bool     per_chunk_rto_enable_   = true;
    double   per_chunk_rto_min_sec_  = 2.5;
    double   per_chunk_rto_max_sec_  = 8.0;
    double   retransmit_sec_         = 10.0;
    uint32_t max_retransmits_        = 8u;
    Slot     slots_[kMaxSlots]{};
};

bool InitMpAccel(uintptr_t host_base, const MpAccelConfig& cfg);
void ShutdownMpAccel();
MpAccelStats GetMpAccelStats();

// ============================================================================
// Phase 3b: Transparent HPAZ + Zstd MP Payload Compression (Vanilla-Safe Fallback)
// ============================================================================
struct HpazHeader {
    uint8_t  magic[4];   // "HPAZ" (0x48, 0x50, 0x41, 0x5A)
    uint8_t  version;    // 1
    uint8_t  flags;      // bit0 = zstd_frame (0x01)
    uint16_t reserved;   // 0
    uint32_t orig_size;  // LE uncompressed byte length
    uint32_t orig_crc32; // LE CRC-32 (zlib-ng) of uncompressed payload
};
static_assert(sizeof(HpazHeader) == 16u, "HpazHeader must be exactly 16 bytes");

enum class HpazDecodeResult : uint8_t {
    NotHpaz      = 0u, // Vanilla passthrough (does not start with "HPAZ")
    Decompressed = 1u, // Valid HPAZ frame decompressed and CRC-32 verified
    CorruptError = 2u, // Starts with "HPAZ" but invalid header/frame/CRC -> fail-closed
};

constexpr size_t   kHpazMinCompressBytes = 65536u;               // 64 KB threshold
constexpr uint32_t kHpazMaxOrigBytes     = 512u * 1024u * 1024u; // 512 MB safety cap

// Compresses [src, src+src_size) into an HPAZ+Zstd wire frame when it saves >= 5%.
// Returns true iff out_wire contains an HPAZ frame; false means transmit raw vanilla bytes.
bool CompressPayloadHpaz(const uint8_t*        src,
                         size_t                src_size,
                         int32_t               level,
                         std::vector<uint8_t>& out_wire,
                         bool                  enforce_min_size = true) noexcept;

// Inspects [wire, wire+wire_size); transparently decompresses HPAZ v1 frames with CRC-32 check,
// passes non-HPAZ vanilla payloads untouched, and fails closed on corrupt HPAZ frames.
HpazDecodeResult DecompressPayloadHpaz(const uint8_t*        wire,
                                       size_t                wire_size,
                                       std::vector<uint8_t>& out_orig) noexcept;

// Invoked immediately after CTransfer::ReceiveChunk returns; transparently replaces
// [xfer+0x60] assembled CPdxArray<uint8_t> when all chunks arrived and payload is HPAZ.
void OnTransferReceiveChunkPost(void* xfer) noexcept;

// Offline-testable helper exercising the exact CPdxArray<uint8_t> + CAllocator replacement path.
HpazDecodeResult ProcessAssembledTransferForTest(void* xfer) noexcept;

} // namespace hoi4_mp
