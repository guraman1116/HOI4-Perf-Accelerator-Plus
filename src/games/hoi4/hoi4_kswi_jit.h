#pragma once

#include <cstdint>

namespace hoi4_sigs {
struct ResolvedSigs;
}

namespace hoi4_accel {

struct KswiJitStats {
    uint64_t l2_jit_hits           = 0;
    uint64_t l2_jit_compiled       = 0;
    uint64_t l2_jit_leaves_inlined = 0;
    uint64_t flag_kswi_hits        = 0;
    uint64_t flag_kswi_misses      = 0;
    uint64_t idea_sse2_hits        = 0;
    uint64_t trade_coalesce_saved  = 0;
    uint64_t trade_coalesce_flushes = 0;
    uint64_t meta_scope_bypasses   = 0;
    uint64_t l2_jit_reordered      = 0;
};

void InstallKswiJitHooks(uintptr_t base,
                         const hoi4_sigs::ResolvedSigs& sigs,
                         uint32_t& hooks_installed,
                         uint32_t& hooks_failed);

void InstallMetaEvalGuardHooks(uintptr_t base,
                               const hoi4_sigs::ResolvedSigs& sigs,
                               uint32_t& hooks_installed,
                               uint32_t& hooks_failed);

void OnKswiJitSessionReset();

void GetKswiJitStats(KswiJitStats& out);

uint8_t EvalBoolTriggerL2Jit(void* self,
                             void* scope,
                             uint8_t mode,
                             uint8_t (__fastcall* orig_fn)(void*, void*));

void BumpFlagContainerEpoch();

void FlushDeferredCountryTrades();

void EnterOffsiteBuildingEffectScope() noexcept;
void ExitOffsiteBuildingEffectScope() noexcept;

struct ScopedOffsiteBuildingEffect {
    bool active;
    explicit ScopedOffsiteBuildingEffect(bool enable = true) noexcept : active(enable) {
        if (active) EnterOffsiteBuildingEffectScope();
    }
    ~ScopedOffsiteBuildingEffect() noexcept {
        if (active) ExitOffsiteBuildingEffectScope();
    }
    ScopedOffsiteBuildingEffect(const ScopedOffsiteBuildingEffect&) = delete;
    ScopedOffsiteBuildingEffect& operator=(const ScopedOffsiteBuildingEffect&) = delete;
};

bool IsInMetaEvalScope() noexcept;
void EnterMetaEvalScope() noexcept;
void ExitMetaEvalScope() noexcept;

struct ScopedMetaEval {
    ScopedMetaEval() noexcept { EnterMetaEvalScope(); }
    ~ScopedMetaEval() noexcept { ExitMetaEvalScope(); }
    ScopedMetaEval(const ScopedMetaEval&) = delete;
    ScopedMetaEval& operator=(const ScopedMetaEval&) = delete;
};

bool IsOffsiteBuildingEffect(void* effect_ptr);

void ShutdownKswiJit(bool process_terminating = false) noexcept;

bool RunKswiJitUnitTests();
bool RunL2JitTransientAbaRegressionTest();
bool RunKswiPurityLatticeJitTest();
bool RunKswiBoolDagFoldJitTest();

}
