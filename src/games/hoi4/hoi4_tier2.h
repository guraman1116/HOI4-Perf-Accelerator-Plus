#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace hoi4_sigs {
struct ResolvedSigs;
}

namespace hoi4_tier2 {

constexpr uint32_t kMaxTrackedCountries = 2048u;
constexpr uint32_t kMaxAiDispatchItems  = 4096u;
constexpr uint32_t kAiMaskWords         = (kMaxAiDispatchItems + 63u) / 64u;

struct Tier2Config {
    bool     enabled               = false; // Master switch (false = 100% vanilla bit-exact)
    bool     checksum_guard        = true;  // Inject Tier-2 config hash into common/defines/zz_hpa_tier2.lua
    bool     dynamic_ai_sleep      = false; // Deterministic 3-tier dynamic AI sleep (CCountryAI tick throttling)
    uint32_t ai_sleep_divisor      = 4u;    // Base throttle divisor for isolated peaceful minors (2..16)
    uint32_t ai_sleep_wake_days    = 14u;   // Post-war wake hysteresis in in-game days (0..90)
    uint32_t ai_strategy_sleep     = 0u;    // 0 = off, 1 = peaceful minors military/unit sleep (domestic normal), 2 = + low-tension peace majors unit freeze
    uint32_t defines_preset        = 0u;    // 0 = off, 1 = balanced, 2 = aggressive
    uint32_t supply_interval_hours = 1u;    // 1 = vanilla, 2..24 = incremental supply update interval

    Tier2Config Normalized() const noexcept;
    bool IsAnyBreakingActive() const noexcept;
    bool NeedsVirtualDefinesFile() const noexcept;
    bool NeedsVirtualAiStrategyFile() const noexcept;
    bool NeedsAnyVirtualFile() const noexcept;
};

enum class AiSleepTier : uint8_t {
    Awake     = 0u, // Major, human player, at war, or within wake hysteresis -> 100% every tick
    Drowsy    = 1u, // Peaceful minor allied with a warring country -> light throttle (base_div / 2)
    DeepSleep = 2u, // Isolated peaceful minor -> dynamic world-load scaled throttle
};

struct CountrySleepInput {
    uint32_t country_idx             = 0u;
    bool     is_ai                   = false;
    bool     is_major                = true;
    bool     is_at_war               = true;
    bool     is_allied_with_war      = false;
};

struct Tier2Stats {
    bool     active                  = false;
    bool     checksum_guard_active   = false;
    bool     vfs_overlay_active      = false;
    bool     ai_sleep_active         = false;
    bool     ai_sleep_resolved       = false;
    bool     supply_decim_active     = false;
    uint32_t config_hash             = 0u;
    char     config_hash_hex[12]{};
    uint32_t ai_strategy_sleep       = 0u;
    uint32_t defines_preset          = 0u;
    uint32_t ai_sleep_divisor        = 4u;
    uint32_t supply_interval_hours   = 1u;
    uint32_t last_world_war_ctrys    = 0u;
    uint32_t last_effective_deep_div = 1u;
    uint64_t vfs_enum_injections     = 0u;
    uint64_t vfs_virtual_opens       = 0u;
    uint64_t vfs_virtual_bytes_read  = 0u;
    uint64_t ai_ticks_total          = 0u;
    uint64_t ai_items_executed       = 0u;
    uint64_t ai_items_skipped_drowsy = 0u;
    uint64_t ai_items_skipped_deep   = 0u;
    uint64_t supply_updates_run      = 0u;
    uint64_t supply_updates_skipped  = 0u;
};

// Pure deterministic canonical config fingerprint (must match C# Tier2BreakingConfig.ComputeConfigHash bit-for-bit!)
std::string BuildCanonicalConfigString(const Tier2Config& cfg);
uint32_t    ComputeTier2ConfigHash(const Tier2Config& cfg) noexcept;
void        FormatConfigHashHex(uint32_t hash, char out_hex[12]) noexcept;
std::string BuildVirtualDefinesLua(const Tier2Config& cfg);
std::string BuildVirtualAiStrategyTxt(const Tier2Config& cfg);

// Pure deterministic dynamic AI sleep state machine (used both live and in offline unit tests)
class DynamicAiSleepEngine {
public:
    void Configure(const Tier2Config& cfg) noexcept;
    void ResetSession() noexcept;

    void NotifyWorldTopologyChanged(int32_t current_day) noexcept;

    uint32_t ComputeEffectiveDeepDivisor(uint32_t world_war_countries, uint32_t active_ai_count) const noexcept;
    uint32_t ComputeDrowsyDivisor() const noexcept;

    // Evaluates one AI country deterministically for (game_day, sub_hour, world_war_countries, active_ai_count).
    // Returns true if this AI country MUST execute on this tick, false to sleep/skip.
    bool EvaluateCountry(const CountrySleepInput& in,
                         int32_t                  game_day,
                         uint32_t                 sub_hour,
                         uint32_t                 world_war_countries,
                         uint32_t                 active_ai_count,
                         AiSleepTier*             out_tier = nullptr) noexcept;

    int32_t GetWakeUntilDay(uint32_t country_idx) const noexcept;

private:
    bool     enabled_             = false;
    uint32_t base_divisor_        = 4u;
    uint32_t wake_days_           = 14u;
    int32_t  global_wake_until_   = -1;
    int32_t  wake_until_day_[kMaxTrackedCountries]{};
};

// Pure deterministic supply update decimator (used both live and in offline unit tests)
class SupplyDecimatorEngine {
public:
    void Configure(uint32_t interval_hours) noexcept;
    void ResetSession() noexcept;
    void NotifyTopologyDirty() noexcept;

    // Returns true if CSupplySystem::UpdateSupply should execute; false to skip this incremental tick.
    bool ShouldExecute(uint8_t bIncremental, int32_t game_day) noexcept;

private:
    uint32_t interval_hours_  = 1u;
    bool     seen_init_       = false;
    bool     topology_dirty_  = false;
    int32_t  last_day_        = -1;
    uint32_t day_sub_hour_    = 0u;
};

// ============================================================================
// Live Plugin Lifecycle & Hook Integration
// ============================================================================

bool InitTier2(uintptr_t host_base, const hoi4_sigs::ResolvedSigs& sigs, const Tier2Config& cfg);
void ShutdownTier2() noexcept;
void OnTier2SessionReset() noexcept;
void NotifyTier2TopologyDirty() noexcept;

Tier2Config GetTier2Config() noexcept;
Tier2Stats  GetTier2Stats() noexcept;

// --- PhysFS VFS Overlay callbacks (invoked by unified PhysFS hook layer in hoi4_save_accel.cpp & hoi4_startup.cpp) ---
bool        IsVfsOverlayActive() noexcept;
void        SetVfsHooksReady(bool ready) noexcept;
const char* GetVirtualFileNameForDir(const char* dir) noexcept;
bool        IsVirtualVfsPath(const char* fname) noexcept;
bool        IsVirtualReadHandle(const void* file) noexcept;
void*       VfsOpenRead(const char* fname) noexcept;
int64_t     VfsReadBytes(void* file, void* buf, uint64_t len) noexcept;
int64_t     VfsReadLegacy(void* file, void* buf, uint32_t obj_sz, uint32_t obj_cnt) noexcept;
int64_t     VfsTell(void* file) noexcept;
int         VfsSeek(void* file, uint64_t pos) noexcept;
int64_t     VfsFileLength(void* file) noexcept;
int         VfsEof(void* file) noexcept;
int         VfsClose(void* file) noexcept;
int         VfsStat(const char* fname, void* out_physfs_stat) noexcept;
int         VfsExists(const char* fname) noexcept;
char**      VfsCloneEnumFilesWithVirtual(const char* dir, char** orig_list) noexcept;
bool        VfsTryFreeClonedEnumList(void* list_var) noexcept;
void        VfsRecordEnumInjection() noexcept;

// --- Dynamic AI Sleep dispatch callbacks (invoked by hoi4_lpt_sched.cpp) ---
bool     IsDynamicAiSleepEnabled() noexcept;
// Prepares the awake bitmask for `data[0..n-1]` (CCountryAI*) for both v[2] and v[3] in the current tick.
// Returns true if an active sleep mask was prepared (and some or all entries were classified);
// returns false on fail-closed (caller must run all entries normally).
bool     PrepareAiDispatchMask(void* const* ai_data, uint32_t n, bool is_phase_v3) noexcept;
bool     ShouldRunAiDispatchIndex(uint32_t idx, bool is_phase_v3) noexcept;
void     FinishAiDispatchMask(bool is_phase_v3) noexcept;

// --- Supply Decimation callback (invoked by hoi4_supply_pwch.cpp) ---
bool     ShouldExecuteSupplyUpdate(uint8_t bIncremental) noexcept;

// --- Offline Unit Tests ---
bool     RunTier2UnitTests();

} // namespace hoi4_tier2
