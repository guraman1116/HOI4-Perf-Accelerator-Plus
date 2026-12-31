#pragma once
#include <cstdint>

namespace hoi4_sigs {
struct ResolvedSigs;
}

namespace hoi4_accel {

struct SupplyPwchStats {
    uint32_t hooks_installed       = 0u;
    uint32_t hooks_failed          = 0u;

    uint64_t dijkstra_hits         = 0u;
    uint64_t dijkstra_misses       = 0u;
    uint64_t dijkstra_replays      = 0u;
    uint64_t rail_hash_skips       = 0u;
    uint64_t rail_hash_changes     = 0u;
    uint64_t full_supply_resets    = 0u;

    uint64_t naval_scatter_skips   = 0u;
    uint64_t naval_scatter_misses  = 0u;

    uint64_t tls_memo_hits         = 0u;
    uint64_t tls_memo_misses       = 0u;
    uint64_t tls_memo_fallbacks    = 0u;

    uint64_t hub_hoist_hits        = 0u;
    uint64_t hub_hoist_misses      = 0u;
    uint64_t ally_motor_calls      = 0u;
    uint64_t ally_motor_prereserves = 0u;

    uint64_t sparse_retain_resets  = 0u;
    uint64_t sparse_retain_reuses  = 0u;
    uint64_t sparse_retain_trimmed = 0u;
    uint64_t sparse_retain_neg_hits = 0u;
};

struct SupplyPwchContext {
    using FnDijkCalcHubCost   = int64_t*(__fastcall*)(const uint8_t* r12_sys, int64_t* out, uint64_t pair_u64);
    using FnArr4PushBack      = void*(__fastcall*)(void* arr, const int32_t* val);
    using FnArr4Resize        = void(__fastcall*)(void* arr, int32_t new_size, const int32_t* fill_val);
    using FnGaussMulLeaf      = int64_t*(__fastcall*)(const uint8_t* self, int64_t* out,
                                                      const void* hub, const uint8_t* item);
    using FnSparseLookup      = uint8_t*(__fastcall*)(uint8_t* obj, int32_t key);
    using FnScoreEmplace16    = void*(__fastcall*)(uint8_t* arr, const uint16_t* w0,
                                                   const uint16_t* w2, const int64_t* v8);

    FnDijkCalcHubCost calc_hub_cost_fn   = nullptr;
    FnArr4PushBack    arr4_push_fn       = nullptr;
    FnArr4Resize      arr4_resize_fn     = nullptr;
    FnGaussMulLeaf    gauss_mul_leaf_fn  = nullptr;
    FnSparseLookup    sparse_lookup_fn   = nullptr;
    FnScoreEmplace16  score_emplace16_fn = nullptr;
    bool              sparse_lookup_hooked          = false;
    bool              supply_prov_range_dtor_hooked = false;
};

void InstallSupplyPwchHooks(uintptr_t base,
                            const hoi4_sigs::ResolvedSigs& sigs,
                            const SupplyPwchContext& ctx,
                            uint32_t& hooks_installed,
                            uint32_t& hooks_failed) noexcept;

void InstallSupplyPwchHooks(uintptr_t base,
                            const hoi4_sigs::ResolvedSigs& sigs,
                            uint32_t& hooks_installed,
                            uint32_t& hooks_failed) noexcept;

void OnSupplyPwchSessionReset() noexcept;

void GetSupplyPwchStats(SupplyPwchStats& out) noexcept;

bool TryReplaySupplyDijkstraWitness(bool is_mode2,
                                    uint8_t* r14_out,
                                    const uint8_t* r8_graph,
                                    const uint8_t* r12_sys,
                                    const uint8_t* r9_start,
                                    int32_t num_provs) noexcept;

struct DijkSeaTable {
    struct Port {
        uint32_t row;
        int16_t index;
    };

    explicit DijkSeaTable(const uint8_t* sea) noexcept
        : ports(sea ? *reinterpret_cast<const int16_t* const*>(sea + 0x2C0) : nullptr),
          matrix(sea ? *reinterpret_cast<const uint16_t* const*>(sea + 0x2A8) : nullptr),
          width(sea ? *reinterpret_cast<const int32_t*>(sea + 0x2A0) : 0) {}

    Port Lookup(uint16_t province) const noexcept {
        const int16_t i = ports ? ports[province] : -1;
        if (i < 0 || i >= width) return {0, -1};
        const auto n = static_cast<uint32_t>(i);
        return {n * static_cast<uint32_t>(width) - n * (n + 1) / 2, i};
    }

    uint16_t Distance(Port a, Port b) const noexcept {
        if (!matrix || a.index < 0 || b.index < 0) return 0xFFFFu;
        return a.index <= b.index ? matrix[a.row + b.index] : matrix[b.row + a.index];
    }

private:
    const int16_t* ports;
    const uint16_t* matrix;
    int32_t width;
};

class DijkWitnessCapture {
public:
    DijkWitnessCapture() noexcept = default;

    bool Begin(bool is_mode2,
               uint8_t* r14_out,
               const uint8_t* r8_graph,
               const uint8_t* r12_sys,
               const uint8_t* r9_start,
               int32_t num_provs) noexcept;

    [[nodiscard]] int64_t NavalPushBound(int64_t coarse) const noexcept;

    void NoteRH24Displacement(const uint8_t* base, const uint8_t* first, uint8_t limit) noexcept;

    void NoteSettledLocalHub(int32_t hub_idx, bool pushed_arr148, int32_t prov_u) noexcept;

    void NoteRailLookup(uint16_t u, bool found_outer) noexcept;

    void NoteAllowBlocked(int32_t req_prov) noexcept;

    void NoteAllowPassed(int32_t req_prov) noexcept;

    void NoteNavalHubSettled(uint16_t u, bool used_naval_csr) noexcept;
    void NoteSeaDistance(uint16_t from, uint16_t to, uint16_t distance) noexcept;

    void Commit(uint8_t* r14_out,
                const uint8_t* r8_graph,
                const uint8_t* r12_sys,
                int32_t settled_count, bool mode_dependent = true) noexcept;

    [[nodiscard]] bool IsActive() const noexcept { return active_; }

private:
    bool active_ = false;
};

uint32_t ResolveSupplyCountryIndex(const void* ctry_ctx) noexcept;

bool TrySkipNavalSupplyScatter(void* work,
                               const int16_t* region_zone,
                               const int16_t* region_avoid,
                               uint32_t num_regions,
                               uint32_t cidx) noexcept;

bool TrySkipNavalSupplyScatter(void* work,
                               const uint16_t* region_zone,
                               const uint8_t* region_avoid,
                               uint32_t num_regions,
                               uint32_t cidx) noexcept;

bool TryTlsSupplyMemoProbe(const void* memo_map, uint32_t key, int64_t& out_val) noexcept;

bool TryTlsSupplyMemoLookup(void* memo_map, uint32_t key, int64_t** out_slot) noexcept;

bool TryFastRetainResetSparseData(void* sparse_data) noexcept;

bool TryFastInitRetainedSparseSlot(void* sparse_data, int32_t sz, int32_t key) noexcept;

void OnSparseMapGrowing(void* sparse_data) noexcept;

int32_t ExpandSparseRangeDtorEnd(uint8_t** arr_slot, int32_t begin_idx, int32_t end_idx) noexcept;

int32_t GetSparseRetainActiveCountForTest() noexcept;
uint64_t GetSparseSetGenSumForTest() noexcept;

bool RunSupplyPwchUnitTests();

}
