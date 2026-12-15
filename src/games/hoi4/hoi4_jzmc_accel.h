#pragma once
// Dynamic Modifier AddToModifier, Zero-Alloc ScriptVar & Extended ScriptValEval,
// CPdxStringHashMap TLS Cache, and Canonical L1D-First TradeEligibleScan Fast-Path.

#include <cstdint>

namespace hoi4_sigs {
struct ResolvedSigs;
} // namespace hoi4_sigs

namespace hoi4_accel {

struct JzmcAccelStats {
    uint64_t jzmc_shadow_hits        = 0u;
    uint64_t jzmc_zero_rejects       = 0u;
    uint64_t mod_range_rejects       = 0u;
    uint64_t mod_sse2_hits           = 0u;
    uint64_t dyn_mod_notooltip_skips = 0u;
    uint64_t sv_get_create_stack_hits = 0u;
    uint64_t sv_clear_stack_hits     = 0u;
    uint64_t sv_eval_ext_hits        = 0u;
    uint64_t rvm_fast_hits           = 0u;
    uint64_t strhash_cache_hits      = 0u;
    uint64_t trade_scan_fast_hits    = 0u;
    uint64_t trade_bm_hits           = 0u;
    uint32_t trade_bm_last_n         = 0u;
    uint64_t e5_mod_add_batch_hits   = 0u;
    uint64_t e5_mod_add_keys_merged  = 0u;
    uint64_t e5_mod_add_single_fast  = 0u;
    bool     e5_mod_add_hooked       = false;
    uint64_t e6_mod_copy_scaled_fast = 0u;
    bool     e6_mod_copy_scaled_hooked = false;
};

// CModifier::Clear, CModifier::~CModifier, CDynamicModifierContainer::AddToModifier,
// CScriptedValue::GetOrCreateVariable, CScriptedValue::ClearVariable) and binds
// read-only runtime pointers from ResolvedSigs.
void InstallJzmcAccelHooks(uintptr_t base,
                           const hoi4_sigs::ResolvedSigs& sigs,
                           uint32_t& hooks_installed,
                           uint32_t& hooks_failed) noexcept;

void SetRvmFastEnabled(bool enabled) noexcept;
void SetTradeBitmatrixEnabled(bool enabled) noexcept;
void SetScriptValOptEnabled(bool enabled) noexcept;
void SetModAddBatchEnabled(bool enabled) noexcept;
uint8_t* ResolveVarMapFastForDetour(const uint8_t* sv, void* scope_ctx) noexcept;

void OnJzmcSessionReset() noexcept;

void GetJzmcAccelStats(JzmcAccelStats& out) noexcept;

// Returns true and writes exact result to `*out_val` when resolved by J-ZMC
// shadow, range-reject, or SSE2 small-array scan (size <= 8); returns false to
// fall back to the caller's branchless binary search / slow DLC path.
bool TryJzmcModifierGetValue(const void* mod, uint32_t mod_id, int64_t* out_val) noexcept;

// `sz > 8` slow path (caller already verified `sz > 8`, `data != nullptr`, and
// `data[0].id <= mod_id <= data[sz - 1].id`). Zero redundant Tier 2/3 checks.
bool TryJzmcShadowOnly(const void* mod_raw, uint32_t mod_id, int64_t* out_val) noexcept;

// CCountry::CalcModifier, CModifier::AddSingle, CModifier::Clear, ~CModifier).
void PublishJzmcModifierShadow(const void* mod) noexcept;
void InvalidateJzmcModifierShadow(const void* mod) noexcept;

bool TryFastScriptValEvalExt(const uint8_t* sv,
                             int64_t* out,
                             void* a3,
                             void* a4,
                             uint8_t a5) noexcept;

// Caches string -> Hash61 only; always walks the live bucket chain.
bool TryFastStrHashMapFind(const void* map, const void* key_str, void** out_result) noexcept;

bool TryFastTradeEligibleScan(void* ctx_raw, const int32_t* range) noexcept;

// Worker-batched spinlock & atomic coalescing across LPT TradeP1 slots.
// Accumulates TradePairItem24 + matched count in TLS across all countries popped by a worker,
// acquiring ctx+0x18 spinlock and total_cnt atomic ONCE per worker instead of once per country.
void BeginTradeScanWorkerBatch(void* ctx_raw) noexcept;
void EndTradeScanWorkerBatch(void* ctx_raw) noexcept;

struct ScopedTradeScanWorkerBatch {
    void* ctx = nullptr;
    explicit ScopedTradeScanWorkerBatch(void* c) noexcept : ctx(c) {
        if (ctx) BeginTradeScanWorkerBatch(ctx);
    }
    ~ScopedTradeScanWorkerBatch() noexcept {
        if (ctx) EndTradeScanWorkerBatch(ctx);
    }
    ScopedTradeScanWorkerBatch(const ScopedTradeScanWorkerBatch&) = delete;
    ScopedTradeScanWorkerBatch& operator=(const ScopedTradeScanWorkerBatch&) = delete;
};

// L1-resident transposed trade-influence bitmatrix built once per TradeP1 dispatch.
bool BeginTradeTiBitmatrix() noexcept;
void EndTradeTiBitmatrix(bool owned) noexcept;

struct ScopedTradeTiBitmatrix {
    bool owned = false;
    ScopedTradeTiBitmatrix() noexcept : owned(BeginTradeTiBitmatrix()) {}
    ~ScopedTradeTiBitmatrix() noexcept { EndTradeTiBitmatrix(owned); }
    ScopedTradeTiBitmatrix(const ScopedTradeTiBitmatrix&) = delete;
    ScopedTradeTiBitmatrix& operator=(const ScopedTradeTiBitmatrix&) = delete;
};

bool RunJzmcAccelUnitTests() noexcept;

} // namespace hoi4_accel
