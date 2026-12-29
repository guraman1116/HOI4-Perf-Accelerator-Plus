#pragma once
#include <cstdint>

namespace hoi4_sigs {
struct ResolvedSigs;
}

namespace hoi4_sim {

struct LateAccelContext {
    using FnScriptValEval    = int64_t*(__fastcall*)(const uint8_t* sv, int64_t* out, void* a3, void* a4, uint8_t a5);
    using FnGetTempVarMap    = const uint8_t*(__fastcall*)();
    using FnResolveVarMap    = const uint8_t*(__fastcall*)(
        const uint8_t* sv, void* scope_ctx, int32_t* out_a, int32_t* out_b,
        void* p1, void* p2, void* p3, void* p4, void* p5, void* p6);
    using FnHoi4OpNew        = void*(__fastcall*)(size_t sz);
    using FnSvGuardCtor       = void*(__fastcall*)(void* guard, void* scope, uint8_t write_back);
    using FnSvGuardDtor       = void(__fastcall*)(void* guard);
    using FnStatePathRecon    = void(__fastcall*)(void* node, void* out_path, int32_t depth);
    using FnGetProvEdgeTarget = void*(__fastcall*)(const uint8_t* prov, int32_t idx);

    FnScriptValEval       eval_sv_fn              = nullptr;
    FnGetTempVarMap       get_temp_vm_fn          = nullptr;
    FnResolveVarMap       resolve_vm_fn           = nullptr;
    FnHoi4OpNew           op_new_fn               = nullptr;
    FnSvGuardCtor         sv_guard_ctor_fn        = nullptr;
    FnSvGuardDtor         sv_guard_dtor_fn        = nullptr;
    FnStatePathRecon      state_path_recon_fn     = nullptr;
    FnGetProvEdgeTarget   get_prov_edge_target_fn = nullptr;
    const uint32_t*       tls_index_slot          = nullptr;
    const uint8_t*        prof_enabled_slot       = nullptr;
    const uint8_t* const* gamestate_slot          = nullptr;
    const uint8_t* const* sea_dist_slot           = nullptr;
    uint32_t              off_gs_tag_to_idx       = 0u;
    uint32_t              off_gs_countries        = 0u;
    bool                  enable_prod_arena_opt      = true;
    bool                  enable_supply_lambdas_opt  = true;
    bool                  enable_can_produce_opt     = true;
    bool                  enable_crt_memcmp_sse2     = true;
    bool                  enable_sim_leaf_inlines    = true;
    bool                  enable_air_hotspot_opt     = true;
};

struct LateAccelStats {
    uint32_t hooks_installed   = 0u;
    uint32_t erms_patches      = 0u;
    uint32_t wx_micro_stubs    = 0u;
    uint64_t cgui_null_rescued = 0u;
    uint64_t sup_l6_batches    = 0u;
    uint64_t sup_l4_batches    = 0u;
    uint64_t sup_lrst_batches  = 0u;
    uint64_t scope_tree_noop   = 0u;
    uint64_t mct_static_fast   = 0u;
    uint64_t lxd_army_batches  = 0u;
    uint64_t lxd_air_batches   = 0u;
    uint64_t land_astar_fast   = 0u;
    uint64_t org_scope_skip    = 0u;
    uint64_t frt_dbg_skip      = 0u;
    uint32_t refptr_patched    = 0u;
    uint32_t openlist_patched  = 0u;
    uint64_t sup_ctry2_fast    = 0u;
    uint64_t eq_chain_fast     = 0u;
    uint64_t str_ratio_fast    = 0u;
    uint64_t prod_memo_hits    = 0u;
    uint64_t prod_vtc_hits     = 0u;
    uint64_t supply_flow_fast  = 0u;
    uint64_t arena_zero_fast   = 0u;
    uint64_t e4_sup_lambda_batches = 0u;
    uint64_t e4_can_produce_fast   = 0u;
    uint32_t e5_hooks_installed    = 0u;
    bool     e5_crt_memcmp_hooked  = false;
    uint64_t e5_route_minvals_fast = 0u;
    uint64_t e5_unit_str_cap_fast  = 0u;
    uint64_t e5_airbase_metric_fast = 0u;
    uint64_t e5_calc_air_score_fast = 0u;
    uint64_t e5_collect_wings_fast  = 0u;
    uint64_t sw_remove_guarded      = 0u;
};

struct ScriptedWindowRemoveGuardSpec {
    uint32_t fn_remove_window_rva        = 0u;
    uint32_t fn_remove_child_by_ptr_rva  = 0u;
    uint32_t fn_remove_child_by_name_rva = 0u;
    uint32_t off_dirty_flag              = 0u;
    uint32_t off_window                  = 0u;
    uint32_t off_parent                  = 0u;
    uint8_t  near_len                    = 0u;
};

bool ResolveScriptedWindowRemoveGuard(uintptr_t mapped_base,
                                      bool live,
                                      ScriptedWindowRemoveGuardSpec& out) noexcept;

bool TryFormatDynamicVarPrefix(const uint8_t* prefix_sv,
                               void* scope_ctx,
                               char* dst,
                               size_t max_len,
                               size_t& out_len) noexcept;

void PrepareLateAccelContext(uintptr_t host_base, const LateAccelContext& ctx) noexcept;

bool InitLateAccel(uintptr_t host_base, const LateAccelContext& ctx);

LateAccelStats GetLateAccelStats() noexcept;

int64_t CalcAirScoreWingTermForTest(int64_t stat, int64_t cnt) noexcept;

bool RunLateAccelUnitTests();

bool VerifyLandAStarBindingOffline(uintptr_t mapped_base,
                                   uint32_t rva_land_astar,
                                   uint8_t near_land_astar) noexcept;

bool VerifyWaveE3BindingsOffline(uintptr_t mapped_base,
                                 uint32_t rva_prod_hourly_update,
                                 uint8_t near_prod_hourly_update,
                                 uint32_t rva_supply_flow_collect,
                                 uint8_t near_supply_flow_collect,
                                 uint32_t rva_arena_alloc40_zero,
                                 uint8_t near_arena_alloc40_zero,
                                 uint32_t rva_assert_enabled_flag) noexcept;

bool VerifyWaveE4BindingsOffline(uintptr_t mapped_base,
                                 const hoi4_sigs::ResolvedSigs& s) noexcept;

bool VerifyWaveE5BindingsOffline(uintptr_t mapped_base,
                                 const hoi4_sigs::ResolvedSigs& s) noexcept;

}
