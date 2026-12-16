#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "hoi4_tier2.h"
#include "hoi4_sigs.h"
#include "sig_engine.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace hoi4_tier2 {

namespace {

constexpr char kVirtualDefinesDir[]          = "common/defines";
constexpr char kVirtualDefinesFileName[]     = "zz_hpa_tier2.lua";
constexpr char kVirtualDefinesFullPath[]     = "common/defines/zz_hpa_tier2.lua";
constexpr char kVirtualAiStrategyDir[]       = "common/ai_strategy";
constexpr char kVirtualAiStrategyFileName[]  = "zz_hpa_tier2_ai_sleep.txt";
constexpr char kVirtualAiStrategyFullPath[]  = "common/ai_strategy/zz_hpa_tier2_ai_sleep.txt";

// Matches PhysFS 3.x PHYSFS_Stat ABI on Win64 (40 bytes)
struct PhysfsStat3 {
    int64_t filesize;
    int64_t modtime;
    int64_t createtime;
    int64_t accesstime;
    int32_t filetype; // 0 = PHYSFS_FILETYPE_REGULAR
    int32_t readonly;
};
static_assert(sizeof(PhysfsStat3) == 40u, "PhysfsStat3 ABI must be 40 bytes");

// Layout-compatible with PHYSFS_File header (`+0x00 opaque`, `+0x08 forReading=1`)
struct VirtualReadHandle {
    void*       opaque_compat = nullptr;
    uint8_t     for_reading   = 1u;
    uint8_t     pad_[7]{};
    const char* data          = nullptr;
    size_t      size          = 0u;
    size_t      pos           = 0u;
};

struct ClonedEnumList {
    std::vector<char*>       ptrs;
    std::vector<std::string> owned_strings;
};

Tier2Config g_cfg{};
uint32_t    g_config_hash = 0u;
char        g_config_hash_hex[12] = "00000000";
std::string g_virtual_lua;
std::string g_virtual_ai_strategy;

std::atomic<bool>     g_active{false};
std::atomic<bool>     g_vfs_active{false};
std::atomic<bool>     g_ai_sleep_active{false};
std::atomic<bool>     g_supply_decim_active{false};

// Virtual handle tracking
SRWLOCK                                                g_vfs_lock = SRWLOCK_INIT;
std::unordered_map<const void*, VirtualReadHandle*>    g_vfs_handles;
std::unordered_map<const void*, ClonedEnumList*>       g_vfs_enum_lists;
std::atomic<uint32_t>                                  g_vfs_open_handles{0u};
std::atomic<uint32_t>                                  g_vfs_open_lists{0u};

// Live game-state bindings for Dynamic AI Sleep & Supply Decimation
const uint8_t* const* g_gamestate_slot       = nullptr;
const int32_t*        g_score_day_ptr        = nullptr;
uint32_t              g_off_gs_countries     = 0u;
uint32_t              g_off_country_is_major = 0u;
uint32_t              g_off_gs_ai_flag_a     = 0u;
uint32_t              g_off_gs_ai_flag_b     = 0u;
uint32_t              g_ally_rel_type_id     = 0u;

// Runtime 0-RVA proved CCountryAI* <-> CCountry* bridge
enum class AiCountryBridgeKind : uint8_t {
    Unresolved = 0u,
    Failed     = 1u,
    AiToCtry   = 2u, // *(CCountryAI* + off) == CCountry*
    CtryToAi   = 3u, // *(CCountry*   + off) == CCountryAI*
};

AiCountryBridgeKind                                    g_bridge_kind = AiCountryBridgeKind::Unresolved;
uint32_t                                               g_bridge_off  = 0u;
const uint8_t*                                         g_bridge_gs   = nullptr;
std::unordered_map<uintptr_t, uint32_t>                g_ai_to_ctry_idx;

DynamicAiSleepEngine                                   g_ai_engine{};
SupplyDecimatorEngine                                  g_supply_engine{};

// Active tick dispatch state (populated on Main thread before ParallelFor, read lock-free by workers)
int32_t                                                g_ai_last_day            = -1;
uint32_t                                               g_ai_day_sub_hour        = 0u;
uint32_t                                               g_ai_mask_count          = 0u;
void* const*                                           g_ai_mask_data_ptr       = nullptr;
const void*                                            g_ai_mask_first_item     = nullptr;
const void*                                            g_ai_mask_last_item      = nullptr;
std::atomic<bool>                                      g_ai_mask_valid{false};
alignas(64) uint64_t                                   g_ai_run_mask[kAiMaskWords]{};

// Telemetry counters
std::atomic<uint32_t> g_last_world_war_ctrys{0u};
std::atomic<uint32_t> g_last_effective_deep_div{1u};
std::atomic<uint64_t> g_stat_vfs_enum_inj{0u};
std::atomic<uint64_t> g_stat_vfs_opens{0u};
std::atomic<uint64_t> g_stat_vfs_bytes{0u};
std::atomic<uint64_t> g_stat_ai_ticks{0u};
std::atomic<uint64_t> g_stat_ai_exec{0u};
std::atomic<uint64_t> g_stat_ai_skip_drowsy{0u};
std::atomic<uint64_t> g_stat_ai_skip_deep{0u};
std::atomic<uint64_t> g_stat_supply_run{0u};
std::atomic<uint64_t> g_stat_supply_skip{0u};

inline char ToLowerAscii(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
}

bool NormalizeVfsPath(const char* raw, char (&out)[256], size_t& out_len) noexcept {
    out[0] = '\0';
    out_len = 0u;
    if (!raw || !raw[0]) return false;
    while (*raw == '/' || *raw == '\\') ++raw;
    size_t n = 0u;
    bool prev_slash = false;
    for (const char* p = raw; *p; ++p) {
        char c = ToLowerAscii(*p);
        if (c == '\\') c = '/';
        if (c == '/') {
            if (prev_slash) continue;
            prev_slash = true;
        } else {
            prev_slash = false;
        }
        if (n + 1u >= sizeof(out)) return false;
        out[n++] = c;
    }
    while (n > 0u && out[n - 1u] == '/') --n;
    out[n] = '\0';
    out_len = n;
    return n > 0u;
}

inline int32_t ReadDeterministicGameDay() noexcept {
    if (!g_score_day_ptr) return 0;
    __try {
        const int32_t d = *g_score_day_ptr;
        return (d >= 0 && d < 10000000) ? d : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool SafeReadPtr(const uint8_t* base, uint32_t off, uintptr_t& out_ptr) noexcept {
    out_ptr = 0u;
    if (!base) return false;
    __try {
        out_ptr = *reinterpret_cast<const uintptr_t*>(base + off);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadGsAiFlagArrays(const uint8_t* gs,
                            uint32_t off_a,
                            uint32_t off_b,
                            const uint8_t*& out_a,
                            int32_t& out_cnt_a,
                            const uint8_t*& out_b,
                            int32_t& out_cnt_b) noexcept {
    out_a = nullptr;
    out_b = nullptr;
    out_cnt_a = 0;
    out_cnt_b = 0;
    if (!gs || !off_a || !off_b) return false;
    __try {
        const auto* pa = *reinterpret_cast<const uint8_t* const*>(gs + off_a);
        const int32_t sa = *reinterpret_cast<const int32_t*>(gs + off_a + 0x0Cu);
        const auto* pb = *reinterpret_cast<const uint8_t* const*>(gs + off_b);
        const int32_t sb = *reinterpret_cast<const int32_t*>(gs + off_b + 0x0Cu);
        if (!pa || !pb || sa <= 0 || sb <= 0 ||
            sa > static_cast<int32_t>(kMaxTrackedCountries) ||
            sb > static_cast<int32_t>(kMaxTrackedCountries)) {
            return false;
        }
        out_a = pa;
        out_cnt_a = sa;
        out_b = pb;
        out_cnt_b = sb;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadU8(const uint8_t* base, uint32_t off, uint8_t& out_val) noexcept {
    out_val = 0u;
    if (!base) return false;
    __try {
        out_val = base[off];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadI32(const uint8_t* base, uint32_t off, int32_t& out_val) noexcept {
    out_val = 0;
    if (!base) return false;
    __try {
        out_val = *reinterpret_cast<const int32_t*>(base + off);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadCountryArray(const uint8_t* gs,
                          const uint8_t* const*& out_countries,
                          int32_t& out_count) noexcept {
    out_countries = nullptr;
    out_count = 0;
    if (!gs || !g_off_gs_countries) return false;
    __try {
        const auto* const* arr = *reinterpret_cast<const uint8_t* const* const*>(gs + g_off_gs_countries);
        const int32_t cnt = *reinterpret_cast<const int32_t*>(gs + g_off_gs_countries + 0x0Cu);
        if (!arr || cnt <= 0 || cnt > static_cast<int32_t>(kMaxTrackedCountries)) return false;
        out_countries = arr;
        out_count = cnt;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Checks whether a country is currently at war by scanning CCountry+0xF88 (diplo_mgr) -> rels -> rel+0x2E8 (CWar*).
// Uses the exact verified offsets from hoi4_sim_accel.cpp (DetourIsAtWarWith) & hoi4_kswi_jit.cpp.
bool SafeCountryIsAtWar(const uint8_t* ctry, bool& out_at_war) noexcept {
    out_at_war = true; // Fail closed: treat unreadable country as at war (awake)
    if (!ctry) return false;
    __try {
        const uint8_t* const diplo_mgr = *reinterpret_cast<const uint8_t* const*>(ctry + 0xF88);
        if (!diplo_mgr) {
            out_at_war = false;
            return true;
        }
        const uint8_t* const* const rels = *reinterpret_cast<const uint8_t* const* const*>(diplo_mgr + 0x08);
        const int32_t rel_cnt = *reinterpret_cast<const int32_t*>(diplo_mgr + 0x14);
        if (!rels || rel_cnt <= 0 || rel_cnt > static_cast<int32_t>(kMaxTrackedCountries)) {
            out_at_war = false;
            return true;
        }
        for (int32_t i = 0; i < rel_cnt; ++i) {
            const uint8_t* const rel = rels[i];
            if (!rel) continue;
            const uint8_t* const war = *reinterpret_cast<const uint8_t* const*>(rel + 0x2E8);
            if (war && war[0x49] == 0u) {
                out_at_war = true;
                return true;
            }
        }
        out_at_war = false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out_at_war = true;
        return false;
    }
}

// Reads CCountry -> diplo_mgr (+0xF88) -> faction pointer (+0x2D8) safely.
bool SafeCountryFaction(const uint8_t* ctry, uint64_t& out_faction) noexcept {
    out_faction = 0ULL;
    if (!ctry) return false;
    __try {
        const uint8_t* const diplo_mgr = *reinterpret_cast<const uint8_t* const*>(ctry + 0xF88);
        if (!diplo_mgr) return true;
        out_faction = *reinterpret_cast<const uint64_t*>(diplo_mgr + 0x2D8);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Checks whether a peaceful country has an active faction, alliance, military-access, or subject link
// to any currently warring country, using the exact verified offsets from DetourIsAlliedSlow (hoi4_sim_accel.cpp).
bool SafeCountryIsAlliedWithWar(const uint8_t* ctry,
                                const uint8_t* war_flags,
                                int32_t ctry_cnt,
                                const uint64_t* warring_factions,
                                uint32_t warring_faction_cnt) noexcept {
    if (!ctry || !war_flags || ctry_cnt <= 0) return false;
    __try {
        const uint8_t* const diplo_mgr = *reinterpret_cast<const uint8_t* const*>(ctry + 0xF88);
        if (!diplo_mgr) return false;

        // 1. Same non-zero faction as any warring country (diplo_mgr + 0x2D8)
        const uint64_t my_faction = *reinterpret_cast<const uint64_t*>(diplo_mgr + 0x2D8);
        if (my_faction != 0ULL && warring_factions && warring_faction_cnt > 0u) {
            for (uint32_t f = 0u; f < warring_faction_cnt; ++f) {
                if (warring_factions[f] == my_faction) {
                    return true;
                }
            }
        }

        // 2. Direct military access (+0x2A0), subject/overlord (+0x2B0), or alliance relation (+0x288)
        const uint8_t* const* const rels = *reinterpret_cast<const uint8_t* const* const*>(diplo_mgr + 0x08);
        const int32_t rel_cnt = *reinterpret_cast<const int32_t*>(diplo_mgr + 0x14);
        if (!rels || rel_cnt <= 0) return false;
        const int32_t lim = std::min(rel_cnt, ctry_cnt);
        for (int32_t i = 0; i < lim; ++i) {
            if (!war_flags[i]) continue;
            const uint8_t* const rel = rels[i];
            if (!rel) continue;
            if (*reinterpret_cast<const uint64_t*>(rel + 0x2A0) != 0ULL ||
                *reinterpret_cast<const uint64_t*>(rel + 0x2B0) != 0ULL) {
                return true;
            }
            const uint8_t* const p288 = *reinterpret_cast<const uint8_t* const*>(rel + 0x288);
            if (p288 != nullptr &&
                (g_ally_rel_type_id == 0u ||
                 *reinterpret_cast<const uint32_t*>(p288 + 8) == g_ally_rel_type_id)) {
                return true;
            }
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true; // Fail conservative: elevate to Drowsy rather than DeepSleep
    }
}

// Runtime 0-RVA prover that discovers the exact pointer offset connecting CCountryAI* <-> CCountry*.
// Requires >= 4 distinct unanimous matches with zero ambiguity, otherwise fails closed cleanly.
bool ProveAiCountryBridge(const uint8_t* gs,
                          const uint8_t* const* countries,
                          int32_t ctry_cnt,
                          void* const* ai_data,
                          uint32_t n) noexcept {
    if (n < 4u || ctry_cnt < 4) return false;

    std::unordered_map<uintptr_t, uint32_t> ctry_set;
    ctry_set.reserve(static_cast<size_t>(ctry_cnt) * 2u);
    for (int32_t c = 0; c < ctry_cnt; ++c) {
        if (countries[c]) {
            ctry_set.emplace(reinterpret_cast<uintptr_t>(countries[c]), static_cast<uint32_t>(c));
        }
    }
    if (ctry_set.size() < 4u) return false;

    const uint32_t sample_n = std::min<uint32_t>(n, 16u);

    // Strategy 1: CCountryAI* + off == CCountry* (scan 0x08..0x180, 8-byte aligned)
    uint32_t found_ai_off = 0u;
    uint32_t ai_off_hits  = 0u;
    for (uint32_t off = 0x08u; off <= 0x180u; off += 8u) {
        std::unordered_set<uintptr_t> seen_ctrys;
        bool all_ok = true;
        uint32_t valid_samples = 0u;
        for (uint32_t i = 0u; i < sample_n; ++i) {
            const auto* ai_p = static_cast<const uint8_t*>(ai_data[i]);
            if (!ai_p) continue;
            uintptr_t ptr = 0u;
            if (!SafeReadPtr(ai_p, off, ptr)) {
                all_ok = false;
                break;
            }
            if (ctry_set.find(ptr) == ctry_set.end()) {
                all_ok = false;
                break;
            }
            seen_ctrys.insert(ptr);
            ++valid_samples;
        }
        if (all_ok && valid_samples >= 4u && seen_ctrys.size() == valid_samples) {
            found_ai_off = off;
            ++ai_off_hits;
        }
    }
    if (ai_off_hits == 1u) {
        g_bridge_kind = AiCountryBridgeKind::AiToCtry;
        g_bridge_off  = found_ai_off;
        g_bridge_gs   = gs;
        return true;
    }

    // Strategy 2: CCountry* + off == CCountryAI* (scan 0x08..0x1800, 8-byte aligned)
    std::unordered_set<uintptr_t> ai_set;
    ai_set.reserve(static_cast<size_t>(n) * 2u);
    for (uint32_t i = 0u; i < n; ++i) {
        if (ai_data[i]) ai_set.insert(reinterpret_cast<uintptr_t>(ai_data[i]));
    }
    if (ai_set.size() < 4u) return false;

    uint32_t found_ctry_off = 0u;
    uint32_t ctry_off_hits  = 0u;
    for (uint32_t off = 0x08u; off <= 0x1800u; off += 8u) {
        std::unordered_set<uintptr_t> matched_ais;
        bool any_bad_ptr = false;
        for (int32_t c = 0; c < ctry_cnt; ++c) {
            const uint8_t* const cp = countries[c];
            if (!cp) continue;
            uintptr_t ptr = 0u;
            if (!SafeReadPtr(cp, off, ptr)) {
                any_bad_ptr = true;
                break;
            }
            if (ptr != 0u && ai_set.find(ptr) != ai_set.end()) {
                matched_ais.insert(ptr);
            }
        }
        if (!any_bad_ptr && matched_ais.size() >= std::min<size_t>(ai_set.size(), 4u) &&
            matched_ais.size() * 2u >= ai_set.size()) {
            found_ctry_off = off;
            ++ctry_off_hits;
        }
    }
    if (ctry_off_hits == 1u) {
        g_bridge_kind = AiCountryBridgeKind::CtryToAi;
        g_bridge_off  = found_ctry_off;
        g_bridge_gs   = gs;
        return true;
    }

    g_bridge_kind = AiCountryBridgeKind::Failed;
    g_bridge_off  = 0u;
    g_bridge_gs   = gs;
    return false;
}

VirtualReadHandle* LookupVirtualHandle(const void* file) noexcept {
    if (!file || g_vfs_open_handles.load(std::memory_order_acquire) == 0u) return nullptr;
    AcquireSRWLockShared(&g_vfs_lock);
    auto it = g_vfs_handles.find(file);
    VirtualReadHandle* h = (it != g_vfs_handles.end()) ? it->second : nullptr;
    ReleaseSRWLockShared(&g_vfs_lock);
    return h;
}

} // namespace

// ============================================================================
// Tier2Config & Canonical Hash / Virtual Defines Lua Builder
// ============================================================================

Tier2Config Tier2Config::Normalized() const noexcept {
    Tier2Config out = *this;
    out.ai_sleep_divisor      = std::clamp<uint32_t>(out.ai_sleep_divisor, 2u, 16u);
    out.ai_sleep_wake_days    = std::clamp<uint32_t>(out.ai_sleep_wake_days, 0u, 90u);
    out.ai_strategy_sleep     = std::min<uint32_t>(out.ai_strategy_sleep, 2u);
    out.defines_preset        = std::min<uint32_t>(out.defines_preset, 2u);
    out.supply_interval_hours = std::clamp<uint32_t>(out.supply_interval_hours, 1u, 24u);
    return out;
}

bool Tier2Config::IsAnyBreakingActive() const noexcept {
    if (!enabled) return false;
    const Tier2Config n = Normalized();
    return n.dynamic_ai_sleep || n.ai_strategy_sleep > 0u || n.defines_preset > 0u || n.supply_interval_hours > 1u;
}

bool Tier2Config::NeedsVirtualDefinesFile() const noexcept {
    if (!enabled) return false;
    const Tier2Config n = Normalized();
    return (n.IsAnyBreakingActive() && n.checksum_guard) || (n.defines_preset > 0u);
}

bool Tier2Config::NeedsVirtualAiStrategyFile() const noexcept {
    if (!enabled) return false;
    const Tier2Config n = Normalized();
    return n.ai_strategy_sleep > 0u;
}

bool Tier2Config::NeedsAnyVirtualFile() const noexcept {
    return NeedsVirtualDefinesFile() || NeedsVirtualAiStrategyFile();
}

std::string BuildCanonicalConfigString(const Tier2Config& raw_cfg) {
    const Tier2Config cfg = raw_cfg.Normalized();
    if (!cfg.IsAnyBreakingActive()) {
        return {};
    }
    char buf[256]{};
    const uint32_t eff_div  = cfg.dynamic_ai_sleep ? cfg.ai_sleep_divisor : 0u;
    const uint32_t eff_wake = cfg.dynamic_ai_sleep ? cfg.ai_sleep_wake_days : 0u;
    _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                "ai_sleep=%u;ai_sleep_div=%u;ai_sleep_wake=%u;ai_strat=%u;defines=%u;supply_interval=%u;",
                cfg.dynamic_ai_sleep ? 1u : 0u,
                eff_div,
                eff_wake,
                cfg.ai_strategy_sleep,
                cfg.defines_preset,
                cfg.supply_interval_hours);
    return std::string(buf);
}

uint32_t ComputeTier2ConfigHash(const Tier2Config& cfg) noexcept {
    const std::string canonical = BuildCanonicalConfigString(cfg);
    if (canonical.empty()) return 0u;
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : canonical) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    uint32_t folded = static_cast<uint32_t>(h ^ (h >> 32));
    return (folded != 0u) ? folded : 1u;
}

void FormatConfigHashHex(uint32_t hash, char out_hex[12]) noexcept {
    if (!out_hex) return;
    _snprintf_s(out_hex, 12u, _TRUNCATE, "%08X", hash);
}

std::string BuildVirtualDefinesLua(const Tier2Config& raw_cfg) {
    const Tier2Config cfg = raw_cfg.Normalized();
    if (!cfg.NeedsVirtualDefinesFile()) {
        return {};
    }

    const uint32_t hash = ComputeTier2ConfigHash(cfg);
    char hex[12]{};
    FormatConfigHashHex(hash, hex);
    const std::string canonical = BuildCanonicalConfigString(cfg);

    std::string lua;
    lua.reserve(2048u);
    lua += "-- HOI4-Perf-Accelerator-Plus Tier 2 Breaking Config (Virtual VFS Overlay)\n";
    lua += "-- HPA_TIER2_HASH=";
    lua += hex;
    lua += "\n-- HPA_TIER2_CANONICAL=";
    lua += canonical;
    lua += "\n";

    if (cfg.checksum_guard) {
        lua += "NDefines.NGame.CHECKSUM_SALT = (NDefines.NGame.CHECKSUM_SALT or \"\") .. \"_HPA2_";
        lua += hex;
        lua += "\"\n";
    }

    if (cfg.defines_preset == 1u) {
        // Balanced preset: reduces late-game AI division/lend-lease/expeditionary/recalc spam while preserving HOI4 feel
        lua += "\n-- Tier 2 Defines Preset: Balanced (1)\n";
        lua += "NDefines.NGame.LAG_DAYS_FOR_LOWER_SPEED = 15\n";
        lua += "NDefines.NGame.LAG_DAYS_FOR_PAUSE = 45\n";
        lua += "NDefines.NGame.TRADE_ROUTE_RECALCULATE_FREQUENCY_DAYS = 90\n";
        lua += "NDefines.NGame.COMBAT_LOG_MAX_MONTHS = 6\n";
        lua += "NDefines.NCountry.EVENT_PROCESS_OFFSET = 30\n";
        lua += "NDefines.NAI.WANTED_UNITS_MAX_WANTED_CAP = 300\n";
        lua += "NDefines.NAI.WANTED_UNITS_INDUSTRY_FACTOR = 1.30\n";
        lua += "NDefines.NAI.MIN_FIELD_STRENGTH_TO_BUILD_UNITS = 0.80\n";
        lua += "NDefines.NAI.HOURS_BETWEEN_ENCIRCLEMENT_DISCOVERY = 120\n";
        lua += "NDefines.NAI.DAYS_BETWEEN_AIR_PRIORITIES_UPDATE = 7\n";
        lua += "NDefines.NAI.AI_UPDATE_ROLES_FREQUENCY_HOURS = 96\n";
        lua += "NDefines.NAI.AI_NAVAL_GOALS_UPDATE_FREQUENCY_DAYS = 14\n";
        lua += "NDefines.NAI.AI_CONVOY_COUNT_CACHE_REBUILD_INTERVAL_HOURS = 48\n";
        lua += "NDefines.NAI.UPDATE_SUPPLY_BOTTLENECKS_FREQUENCY_HOURS = 336\n";
        lua += "NDefines.NAI.UPDATE_SUPPLY_MOTORIZATION_FREQUENCY_HOURS = 96\n";
        lua += "NDefines.NAI.AIFC_UPDATE_FREQUENCY_DAYS = 10\n";
        lua += "NDefines.NAI.AIFC_UNIT_NUDGE_FREQUENCY_DAYS = 30\n";
        lua += "NDefines.NAI.MINIMUM_MONTHLY_LEND_LEASE_EQUIPMENT = 50\n";
        lua += "NDefines.NAI.MAX_REQUEST_EXPEDITIONARIES_ARMY_RATIO = 0.15\n";
        lua += "NDefines.NAI.UPGRADE_DIVISION_RELUCTANCE = 14\n";
    } else if (cfg.defines_preset == 2u) {
        // Aggressive preset: stronger AI division caps and wider AI/event/trade update intervals for maximum late-game speed
        lua += "\n-- Tier 2 Defines Preset: Aggressive (2)\n";
        lua += "NDefines.NGame.LAG_DAYS_FOR_LOWER_SPEED = 20\n";
        lua += "NDefines.NGame.LAG_DAYS_FOR_PAUSE = 60\n";
        lua += "NDefines.NGame.TRADE_ROUTE_RECALCULATE_FREQUENCY_DAYS = 180\n";
        lua += "NDefines.NGame.COMBAT_LOG_MAX_MONTHS = 3\n";
        lua += "NDefines.NCountry.EVENT_PROCESS_OFFSET = 45\n";
        lua += "NDefines.NAI.WANTED_UNITS_MAX_WANTED_CAP = 200\n";
        lua += "NDefines.NAI.WANTED_UNITS_INDUSTRY_FACTOR = 1.00\n";
        lua += "NDefines.NAI.MIN_FIELD_STRENGTH_TO_BUILD_UNITS = 0.85\n";
        lua += "NDefines.NAI.HOURS_BETWEEN_ENCIRCLEMENT_DISCOVERY = 168\n";
        lua += "NDefines.NAI.DAYS_BETWEEN_AIR_PRIORITIES_UPDATE = 14\n";
        lua += "NDefines.NAI.AI_UPDATE_ROLES_FREQUENCY_HOURS = 168\n";
        lua += "NDefines.NAI.AI_NAVAL_GOALS_UPDATE_FREQUENCY_DAYS = 21\n";
        lua += "NDefines.NAI.AI_CONVOY_COUNT_CACHE_REBUILD_INTERVAL_HOURS = 72\n";
        lua += "NDefines.NAI.UPDATE_SUPPLY_BOTTLENECKS_FREQUENCY_HOURS = 504\n";
        lua += "NDefines.NAI.UPDATE_SUPPLY_MOTORIZATION_FREQUENCY_HOURS = 168\n";
        lua += "NDefines.NAI.AIFC_UPDATE_FREQUENCY_DAYS = 15\n";
        lua += "NDefines.NAI.AIFC_UNIT_NUDGE_FREQUENCY_DAYS = 45\n";
        lua += "NDefines.NAI.MINIMUM_MONTHLY_LEND_LEASE_EQUIPMENT = 100\n";
        lua += "NDefines.NAI.MAX_REQUEST_EXPEDITIONARIES_ARMY_RATIO = 0.05\n";
        lua += "NDefines.NAI.UPGRADE_DIVISION_RELUCTANCE = 28\n";
    }

    return lua;
}

std::string BuildVirtualAiStrategyTxt(const Tier2Config& raw_cfg) {
    const Tier2Config cfg = raw_cfg.Normalized();
    if (!cfg.NeedsVirtualAiStrategyFile()) {
        return {};
    }

    const uint32_t hash = ComputeTier2ConfigHash(cfg);
    char hex[12]{};
    FormatConfigHashHex(hash, hex);

    std::string txt;
    txt.reserve(2560u);
    txt += "# HOI4-Perf-Accelerator-Plus Tier 2 Virtual AI Strategy (Domain-Granular Military Sleep)\n";
    txt += "# HPA_TIER2_HASH=";
    txt += hex;
    txt += "\n# Domestic economy (construction, research, focuses, trade, laws) stays 100% normal.\n";
    txt += "# Military unit movement, frontline/garrison shuffling, invasions, and army spam are stopped\n";
    txt += "# for eligible peaceful AI nations and immediately restored upon war (abort_when_not_enabled = yes).\n\n";

    txt += "hpa_tier2_peace_minor_military_sleep = {\n";
    txt += "\tallowed = { always = yes }\n";
    txt += "\tenable = {\n";
    txt += "\t\tis_ai = yes\n";
    txt += "\t\tis_major = no\n";
    txt += "\t\thas_war = no\n";
    txt += "\t\thas_civil_war = no\n";
    txt += "\t}\n";
    txt += "\tabort_when_not_enabled = yes\n\n";
    txt += "\t# Stop peacetime frontline, border, naval invasion, and garrison unit shuffling\n";
    txt += "\tai_strategy = {\n\t\ttype = front_unit_request\n\t\tcountry_trigger = { always = yes }\n\t\tvalue = -1000\n\t}\n";
    txt += "\tai_strategy = {\n\t\ttype = invasion_unit_request\n\t\tcountry_trigger = { always = yes }\n\t\tvalue = -1000\n\t}\n";
    txt += "\tai_strategy = {\n\t\ttype = front_control\n\t\tcountry_trigger = { always = yes }\n\t\tordertype = front\n\t\texecution_type = careful\n\t\texecute_order = no\n\t\tmanual_attack = no\n\t}\n";
    txt += "\tai_strategy = {\n\t\ttype = garrison\n\t\tvalue = -1000\n\t}\n";
    txt += "\tai_strategy = {\n\t\ttype = spare_unit_factor\n\t\tvalue = 100\n\t}\n\n";
    txt += "\t# Stop peacetime minor division training spam (factory construction & research stay normal)\n";
    static constexpr const char* kArmyRoles[] = {
        "infantry", "garrison", "cavalry", "motorized", "mechanized",
        "armor", "mountaineers", "marines", "paratroopers"
    };
    for (const char* role : kArmyRoles) {
        txt += "\tai_strategy = {\n\t\ttype = build_army\n\t\tid = ";
        txt += role;
        txt += "\n\t\tvalue = -1000\n\t}\n";
    }
    static constexpr const char* kCoreRoleRatios[] = { "infantry", "garrison", "armor" };
    for (const char* role : kCoreRoleRatios) {
        txt += "\tai_strategy = {\n\t\ttype = role_ratio\n\t\tid = ";
        txt += role;
        txt += "\n\t\tvalue = -1000\n\t}\n";
    }
    txt += "\tai_strategy = {\n\t\ttype = intelligence_agency_usable_factories\n\t\tvalue = -50\n\t}\n";
    txt += "}\n";

    if (cfg.ai_strategy_sleep >= 2u) {
        txt += "\nhpa_tier2_peace_major_unit_freeze = {\n";
        txt += "\tallowed = { always = yes }\n";
        txt += "\tenable = {\n";
        txt += "\t\tis_ai = yes\n";
        txt += "\t\tis_major = yes\n";
        txt += "\t\thas_war = no\n";
        txt += "\t\thas_civil_war = no\n";
        txt += "\t\tthreat < 0.25\n";
        txt += "\t}\n";
        txt += "\tabort_when_not_enabled = yes\n\n";
        txt += "\t# Majors keep full economy & army buildup, but stop early-game border/garrison unit shuffling\n";
        txt += "\tai_strategy = {\n\t\ttype = front_unit_request\n\t\tcountry_trigger = { always = yes }\n\t\tvalue = -1000\n\t}\n";
        txt += "\tai_strategy = {\n\t\ttype = invasion_unit_request\n\t\tcountry_trigger = { always = yes }\n\t\tvalue = -1000\n\t}\n";
        txt += "\tai_strategy = {\n\t\ttype = front_control\n\t\tcountry_trigger = { always = yes }\n\t\tordertype = front\n\t\texecution_type = careful\n\t\texecute_order = no\n\t\tmanual_attack = no\n\t}\n";
        txt += "\tai_strategy = {\n\t\ttype = garrison\n\t\tvalue = -1000\n\t}\n";
        txt += "\tai_strategy = {\n\t\ttype = spare_unit_factor\n\t\tvalue = 100\n\t}\n";
        txt += "}\n";
    }

    return txt;
}

// ============================================================================
// DynamicAiSleepEngine (100% Deterministic, World-Load Adaptive)
// ============================================================================

void DynamicAiSleepEngine::Configure(const Tier2Config& raw_cfg) noexcept {
    const Tier2Config cfg = raw_cfg.Normalized();
    enabled_      = cfg.enabled && cfg.dynamic_ai_sleep;
    base_divisor_ = cfg.ai_sleep_divisor;
    wake_days_    = cfg.ai_sleep_wake_days;
    ResetSession();
}

void DynamicAiSleepEngine::ResetSession() noexcept {
    global_wake_until_ = -1;
    for (uint32_t i = 0u; i < kMaxTrackedCountries; ++i) {
        wake_until_day_[i] = -1;
    }
}

void DynamicAiSleepEngine::NotifyWorldTopologyChanged(int32_t current_day) noexcept {
    // Brief 2-day global wake window after territory transfer / peace conference so AI settles borders cleanly.
    const int32_t target = current_day + 2;
    if (target > global_wake_until_) {
        global_wake_until_ = target;
    }
}

uint32_t DynamicAiSleepEngine::ComputeEffectiveDeepDivisor(uint32_t world_war_countries,
                                                           uint32_t active_ai_count) const noexcept {
    if (!enabled_) return 1u;
    uint32_t div = base_divisor_;
    // Deterministic world-load escalation: deeper sleep for isolated peaceful minors when WWII is raging
    // or many minor/puppet AI nations exist.
    if (world_war_countries >= 12u || active_ai_count >= 120u) {
        div = std::min<uint32_t>(base_divisor_ * 2u, 16u);
    } else if (world_war_countries >= 4u || active_ai_count >= 90u) {
        div = std::min<uint32_t>(base_divisor_ + (base_divisor_ / 2u), 16u);
    }
    return std::clamp<uint32_t>(div, 2u, 16u);
}

uint32_t DynamicAiSleepEngine::ComputeDrowsyDivisor() const noexcept {
    if (!enabled_) return 1u;
    return std::max<uint32_t>(2u, base_divisor_ / 2u);
}

bool DynamicAiSleepEngine::EvaluateCountry(const CountrySleepInput& in,
                                           int32_t                  game_day,
                                           uint32_t                 sub_hour,
                                           uint32_t                 world_war_countries,
                                           uint32_t                 active_ai_count,
                                           AiSleepTier*             out_tier) noexcept {
    auto set_tier = [&](AiSleepTier t) noexcept {
        if (out_tier) *out_tier = t;
    };

    if (!enabled_ || !in.is_ai || in.is_major || in.country_idx >= kMaxTrackedCountries) {
        set_tier(AiSleepTier::Awake);
        return true;
    }

    if (in.is_at_war) {
        wake_until_day_[in.country_idx] = game_day + static_cast<int32_t>(wake_days_);
        set_tier(AiSleepTier::Awake);
        return true;
    }

    // Wake hysteresis: stay fully awake after leaving a war or right after a peace treaty/state flip.
    if (game_day < wake_until_day_[in.country_idx] || game_day < global_wake_until_) {
        set_tier(AiSleepTier::Awake);
        return true;
    }

    const uint64_t tick_slot =
        static_cast<uint64_t>(std::max<int32_t>(game_day, 0)) * 24ULL + static_cast<uint64_t>(sub_hour);

    if (in.is_allied_with_war) {
        const uint32_t d = ComputeDrowsyDivisor();
        set_tier(AiSleepTier::Drowsy);
        return ((tick_slot + static_cast<uint64_t>(in.country_idx)) % static_cast<uint64_t>(d)) == 0ULL;
    }

    const uint32_t deep_d = ComputeEffectiveDeepDivisor(world_war_countries, active_ai_count);
    set_tier(AiSleepTier::DeepSleep);
    return ((tick_slot + static_cast<uint64_t>(in.country_idx)) % static_cast<uint64_t>(deep_d)) == 0ULL;
}

int32_t DynamicAiSleepEngine::GetWakeUntilDay(uint32_t country_idx) const noexcept {
    return (country_idx < kMaxTrackedCountries) ? wake_until_day_[country_idx] : -1;
}

// ============================================================================
// SupplyDecimatorEngine (100% Deterministic, Full-Reset & Dirty-Safe)
// ============================================================================

void SupplyDecimatorEngine::Configure(uint32_t interval_hours) noexcept {
    interval_hours_ = std::clamp<uint32_t>(interval_hours, 1u, 24u);
    ResetSession();
}

void SupplyDecimatorEngine::ResetSession() noexcept {
    seen_init_      = false;
    topology_dirty_ = false;
    last_day_       = -1;
    day_sub_hour_   = 0u;
}

void SupplyDecimatorEngine::NotifyTopologyDirty() noexcept {
    topology_dirty_ = true;
}

bool SupplyDecimatorEngine::ShouldExecute(uint8_t bIncremental, int32_t game_day) noexcept {
    if (game_day != last_day_) {
        last_day_     = game_day;
        day_sub_hour_ = 0u;
    }
    const uint32_t cur_slot = day_sub_hour_++;

    // Never decimate when disabled, on full reset (bIncremental==0), before session init, or after border change.
    if (interval_hours_ <= 1u || bIncremental == 0u || !seen_init_ || topology_dirty_) {
        seen_init_      = true;
        topology_dirty_ = false;
        return true;
    }

    const uint64_t abs_slot =
        static_cast<uint64_t>(std::max<int32_t>(game_day, 0)) * 24ULL + static_cast<uint64_t>(cur_slot);
    return (abs_slot % static_cast<uint64_t>(interval_hours_)) == 0ULL;
}

// ============================================================================
// Live Lifecycle & Hooks
// ============================================================================

bool InitTier2(uintptr_t host_base, const hoi4_sigs::ResolvedSigs& sigs, const Tier2Config& raw_cfg) {
    g_cfg = raw_cfg.Normalized();
    g_config_hash = ComputeTier2ConfigHash(g_cfg);
    FormatConfigHashHex(g_config_hash, g_config_hash_hex);
    g_virtual_lua         = BuildVirtualDefinesLua(g_cfg);
    g_virtual_ai_strategy = BuildVirtualAiStrategyTxt(g_cfg);

    g_gamestate_slot       = (host_base && sigs.rva_gamestate_ptr)
        ? reinterpret_cast<const uint8_t* const*>(host_base + sigs.rva_gamestate_ptr) : nullptr;
    g_score_day_ptr        = (host_base && sigs.rva_score_day_ptr)
        ? reinterpret_cast<const int32_t*>(host_base + sigs.rva_score_day_ptr) : nullptr;
    g_off_gs_countries     = sigs.off_gs_countries;
    g_off_country_is_major = sigs.off_country_is_major;
    g_off_gs_ai_flag_a     = sigs.off_gs_ai_flag_a;
    g_off_gs_ai_flag_b     = sigs.off_gs_ai_flag_b;
    g_ally_rel_type_id     = sigs.ally_rel_type_id;

    g_ai_engine.Configure(g_cfg);
    g_supply_engine.Configure(g_cfg.enabled ? g_cfg.supply_interval_hours : 1u);

    g_bridge_kind = AiCountryBridgeKind::Unresolved;
    g_bridge_off  = 0u;
    g_bridge_gs   = nullptr;
    g_ai_to_ctry_idx.clear();
    g_ai_mask_valid.store(false, std::memory_order_release);
    g_ai_mask_count      = 0u;
    g_ai_mask_data_ptr   = nullptr;
    g_ai_mask_first_item = nullptr;
    g_ai_mask_last_item  = nullptr;
    g_ai_last_day        = -1;
    g_ai_day_sub_hour    = 0u;

    const bool any_active = g_cfg.IsAnyBreakingActive();
    const bool vfs_on     = !g_virtual_lua.empty() || !g_virtual_ai_strategy.empty();
    const bool ai_on      = g_cfg.enabled && g_cfg.dynamic_ai_sleep &&
                            g_gamestate_slot != nullptr &&
                            g_off_gs_countries != 0u &&
                            g_off_country_is_major != 0u &&
                            g_off_gs_ai_flag_a != 0u &&
                            g_off_gs_ai_flag_b != 0u;
    const bool sup_on     = g_cfg.enabled && g_cfg.supply_interval_hours > 1u;

    g_vfs_active.store(vfs_on, std::memory_order_release);
    g_ai_sleep_active.store(ai_on, std::memory_order_release);
    g_supply_decim_active.store(sup_on, std::memory_order_release);
    g_active.store(any_active, std::memory_order_release);
    return any_active;
}

void ShutdownTier2() noexcept {
    g_active.store(false, std::memory_order_release);
    g_vfs_active.store(false, std::memory_order_release);
    g_ai_sleep_active.store(false, std::memory_order_release);
    g_supply_decim_active.store(false, std::memory_order_release);

    AcquireSRWLockExclusive(&g_vfs_lock);
    for (auto& kv : g_vfs_handles) {
        delete kv.second;
    }
    g_vfs_handles.clear();
    g_vfs_open_handles.store(0u, std::memory_order_release);
    for (auto& kv : g_vfs_enum_lists) {
        delete kv.second;
    }
    g_vfs_enum_lists.clear();
    g_vfs_open_lists.store(0u, std::memory_order_release);
    ReleaseSRWLockExclusive(&g_vfs_lock);
}

void OnTier2SessionReset() noexcept {
    g_ai_engine.ResetSession();
    g_supply_engine.ResetSession();
    g_bridge_kind        = AiCountryBridgeKind::Unresolved;
    g_bridge_off         = 0u;
    g_bridge_gs          = nullptr;
    g_ai_to_ctry_idx.clear();
    g_ai_mask_valid.store(false, std::memory_order_release);
    g_ai_mask_count      = 0u;
    g_ai_mask_data_ptr   = nullptr;
    g_ai_mask_first_item = nullptr;
    g_ai_mask_last_item  = nullptr;
    g_ai_last_day        = -1;
    g_ai_day_sub_hour    = 0u;
}

void NotifyTier2TopologyDirty() noexcept {
    if (!g_active.load(std::memory_order_relaxed)) return;
    g_supply_engine.NotifyTopologyDirty();
    if (g_ai_sleep_active.load(std::memory_order_relaxed)) {
        g_ai_engine.NotifyWorldTopologyChanged(ReadDeterministicGameDay());
    }
}

Tier2Config GetTier2Config() noexcept {
    return g_cfg;
}

Tier2Stats GetTier2Stats() noexcept {
    Tier2Stats out{};
    out.active                  = g_active.load(std::memory_order_acquire);
    out.checksum_guard_active   = out.active && g_cfg.checksum_guard && g_vfs_active.load(std::memory_order_acquire);
    out.vfs_overlay_active      = g_vfs_active.load(std::memory_order_acquire);
    out.ai_sleep_active         = g_ai_sleep_active.load(std::memory_order_acquire);
    out.ai_sleep_resolved       = (g_bridge_kind == AiCountryBridgeKind::AiToCtry ||
                                   g_bridge_kind == AiCountryBridgeKind::CtryToAi);
    out.supply_decim_active     = g_supply_decim_active.load(std::memory_order_acquire);
    out.config_hash             = g_config_hash;
    std::memcpy(out.config_hash_hex, g_config_hash_hex, sizeof(out.config_hash_hex));
    out.ai_strategy_sleep       = g_cfg.ai_strategy_sleep;
    out.defines_preset          = g_cfg.defines_preset;
    out.ai_sleep_divisor        = g_cfg.ai_sleep_divisor;
    out.supply_interval_hours   = g_cfg.supply_interval_hours;
    out.last_world_war_ctrys    = g_last_world_war_ctrys.load(std::memory_order_relaxed);
    out.last_effective_deep_div = g_last_effective_deep_div.load(std::memory_order_relaxed);
    out.vfs_enum_injections     = g_stat_vfs_enum_inj.load(std::memory_order_relaxed);
    out.vfs_virtual_opens       = g_stat_vfs_opens.load(std::memory_order_relaxed);
    out.vfs_virtual_bytes_read  = g_stat_vfs_bytes.load(std::memory_order_relaxed);
    out.ai_ticks_total          = g_stat_ai_ticks.load(std::memory_order_relaxed);
    out.ai_items_executed       = g_stat_ai_exec.load(std::memory_order_relaxed);
    out.ai_items_skipped_drowsy = g_stat_ai_skip_drowsy.load(std::memory_order_relaxed);
    out.ai_items_skipped_deep   = g_stat_ai_skip_deep.load(std::memory_order_relaxed);
    out.supply_updates_run      = g_stat_supply_run.load(std::memory_order_relaxed);
    out.supply_updates_skipped  = g_stat_supply_skip.load(std::memory_order_relaxed);
    return out;
}

// ============================================================================
// PhysFS VFS Overlay (Multi-file: common/defines/*.lua + common/ai_strategy/*.txt)
// ============================================================================

namespace {

const std::string* ResolveVirtualFilePayload(const char* fname) noexcept {
    if (!g_vfs_active.load(std::memory_order_acquire)) return nullptr;
    char norm[256];
    size_t len = 0u;
    if (!NormalizeVfsPath(fname, norm, len)) return nullptr;
    if (!g_virtual_lua.empty() &&
        len == (sizeof(kVirtualDefinesFullPath) - 1u) &&
        std::memcmp(norm, kVirtualDefinesFullPath, len) == 0) {
        return &g_virtual_lua;
    }
    if (!g_virtual_ai_strategy.empty() &&
        len == (sizeof(kVirtualAiStrategyFullPath) - 1u) &&
        std::memcmp(norm, kVirtualAiStrategyFullPath, len) == 0) {
        return &g_virtual_ai_strategy;
    }
    return nullptr;
}

} // namespace

bool IsVfsOverlayActive() noexcept {
    return g_vfs_active.load(std::memory_order_acquire) &&
           (!g_virtual_lua.empty() || !g_virtual_ai_strategy.empty());
}

void SetVfsHooksReady(bool ready) noexcept {
    if (!ready) {
        g_vfs_active.store(false, std::memory_order_release);
    }
}

const char* GetVirtualFileNameForDir(const char* dir) noexcept {
    if (!IsVfsOverlayActive()) return nullptr;
    char norm[256];
    size_t len = 0u;
    if (!NormalizeVfsPath(dir, norm, len)) return nullptr;
    if (!g_virtual_lua.empty() &&
        len == (sizeof(kVirtualDefinesDir) - 1u) &&
        std::memcmp(norm, kVirtualDefinesDir, len) == 0) {
        return kVirtualDefinesFileName;
    }
    if (!g_virtual_ai_strategy.empty() &&
        len == (sizeof(kVirtualAiStrategyDir) - 1u) &&
        std::memcmp(norm, kVirtualAiStrategyDir, len) == 0) {
        return kVirtualAiStrategyFileName;
    }
    return nullptr;
}

bool IsVirtualVfsPath(const char* fname) noexcept {
    return ResolveVirtualFilePayload(fname) != nullptr;
}

bool IsVirtualReadHandle(const void* file) noexcept {
    return LookupVirtualHandle(file) != nullptr;
}

void* VfsOpenRead(const char* fname) noexcept {
    const std::string* payload = ResolveVirtualFilePayload(fname);
    if (!payload) return nullptr;
    auto* h = new (std::nothrow) VirtualReadHandle();
    if (!h) return nullptr;
    h->for_reading = 1u;
    h->data        = payload->data();
    h->size        = payload->size();
    h->pos         = 0u;

    AcquireSRWLockExclusive(&g_vfs_lock);
    g_vfs_handles.emplace(h, h);
    g_vfs_open_handles.fetch_add(1u, std::memory_order_release);
    ReleaseSRWLockExclusive(&g_vfs_lock);

    g_stat_vfs_opens.fetch_add(1u, std::memory_order_relaxed);
    return static_cast<void*>(h);
}

int64_t VfsReadBytes(void* file, void* buf, uint64_t len) noexcept {
    VirtualReadHandle* h = LookupVirtualHandle(file);
    if (!h) return -1;
    if (len == 0u) return 0;
    if (!buf) return -1;
    if (h->pos >= h->size) return 0;
    const size_t avail = h->size - h->pos;
    const size_t take  = static_cast<size_t>(std::min<uint64_t>(len, static_cast<uint64_t>(avail)));
    std::memcpy(buf, h->data + h->pos, take);
    h->pos += take;
    g_stat_vfs_bytes.fetch_add(static_cast<uint64_t>(take), std::memory_order_relaxed);
    return static_cast<int64_t>(take);
}

int64_t VfsReadLegacy(void* file, void* buf, uint32_t obj_sz, uint32_t obj_cnt) noexcept {
    if (obj_sz == 0u || obj_cnt == 0u) return 0;
    const uint64_t total = static_cast<uint64_t>(obj_sz) * static_cast<uint64_t>(obj_cnt);
    const int64_t got = VfsReadBytes(file, buf, total);
    if (got < 0) return -1;
    return got / static_cast<int64_t>(obj_sz);
}

int64_t VfsTell(void* file) noexcept {
    VirtualReadHandle* h = LookupVirtualHandle(file);
    return h ? static_cast<int64_t>(h->pos) : -1;
}

int VfsSeek(void* file, uint64_t pos) noexcept {
    VirtualReadHandle* h = LookupVirtualHandle(file);
    if (!h || pos > static_cast<uint64_t>(h->size)) return 0;
    h->pos = static_cast<size_t>(pos);
    return 1;
}

int64_t VfsFileLength(void* file) noexcept {
    VirtualReadHandle* h = LookupVirtualHandle(file);
    return h ? static_cast<int64_t>(h->size) : -1;
}

int VfsEof(void* file) noexcept {
    VirtualReadHandle* h = LookupVirtualHandle(file);
    if (!h) return 1;
    return (h->pos >= h->size) ? 1 : 0;
}

int VfsClose(void* file) noexcept {
    if (!file || g_vfs_open_handles.load(std::memory_order_acquire) == 0u) return 0;
    VirtualReadHandle* h = nullptr;
    AcquireSRWLockExclusive(&g_vfs_lock);
    auto it = g_vfs_handles.find(file);
    if (it != g_vfs_handles.end()) {
        h = it->second;
        g_vfs_handles.erase(it);
        g_vfs_open_handles.fetch_sub(1u, std::memory_order_release);
    }
    ReleaseSRWLockExclusive(&g_vfs_lock);
    if (!h) return 0;
    delete h;
    return 1;
}

int VfsStat(const char* fname, void* out_physfs_stat) noexcept {
    const std::string* payload = ResolveVirtualFilePayload(fname);
    if (!payload || !out_physfs_stat) return 0;
    auto* st = static_cast<PhysfsStat3*>(out_physfs_stat);
    st->filesize   = static_cast<int64_t>(payload->size());
    st->modtime    = 1700000000LL;
    st->createtime = 1700000000LL;
    st->accesstime = 1700000000LL;
    st->filetype   = 0; // PHYSFS_FILETYPE_REGULAR
    st->readonly   = 1;
    return 1;
}

int VfsExists(const char* fname) noexcept {
    return IsVirtualVfsPath(fname) ? 1 : 0;
}

char** VfsCloneEnumFilesWithVirtual(const char* dir, char** orig_list) noexcept {
    const char* vname = GetVirtualFileNameForDir(dir);
    if (!orig_list || !vname) return nullptr;
    bool already_present = false;
    size_t count = 0u;
    for (char** p = orig_list; *p != nullptr; ++p) {
        if (_stricmp(*p, vname) == 0) {
            already_present = true;
        }
        ++count;
    }
    if (already_present) return nullptr;

    auto* cloned = new (std::nothrow) ClonedEnumList();
    if (!cloned) return nullptr;
    try {
        cloned->owned_strings.reserve(count + 1u);
        cloned->ptrs.reserve(count + 2u);
        for (size_t i = 0u; i < count; ++i) {
            cloned->owned_strings.emplace_back(orig_list[i]);
        }
        cloned->owned_strings.emplace_back(vname);
        for (auto& s : cloned->owned_strings) {
            cloned->ptrs.push_back(s.data());
        }
        cloned->ptrs.push_back(nullptr);
    } catch (...) {
        delete cloned;
        return nullptr;
    }

    char** raw_ptr = cloned->ptrs.data();
    AcquireSRWLockExclusive(&g_vfs_lock);
    g_vfs_enum_lists.emplace(raw_ptr, cloned);
    g_vfs_open_lists.fetch_add(1u, std::memory_order_release);
    ReleaseSRWLockExclusive(&g_vfs_lock);
    g_stat_vfs_enum_inj.fetch_add(1u, std::memory_order_relaxed);
    return raw_ptr;
}

bool VfsTryFreeClonedEnumList(void* list_var) noexcept {
    if (!list_var || g_vfs_open_lists.load(std::memory_order_acquire) == 0u) return false;
    ClonedEnumList* cloned = nullptr;
    AcquireSRWLockExclusive(&g_vfs_lock);
    auto it = g_vfs_enum_lists.find(list_var);
    if (it != g_vfs_enum_lists.end()) {
        cloned = it->second;
        g_vfs_enum_lists.erase(it);
        g_vfs_open_lists.fetch_sub(1u, std::memory_order_release);
    }
    ReleaseSRWLockExclusive(&g_vfs_lock);
    if (!cloned) return false;
    delete cloned;
    return true;
}

void VfsRecordEnumInjection() noexcept {
    g_stat_vfs_enum_inj.fetch_add(1u, std::memory_order_relaxed);
}

// ============================================================================
// Dynamic AI Sleep Live Dispatch Bridge
// ============================================================================

bool IsDynamicAiSleepEnabled() noexcept {
    return g_ai_sleep_active.load(std::memory_order_acquire);
}

bool PrepareAiDispatchMask(void* const* ai_data, uint32_t n, bool is_phase_v3) noexcept {
    if (!g_ai_sleep_active.load(std::memory_order_acquire) || !ai_data || n == 0u || n > kMaxAiDispatchItems) {
        g_ai_mask_valid.store(false, std::memory_order_release);
        return false;
    }

    // Phase v[3] reuses the exact same per-country wake mask computed by phase v[2] in the same tick!
    if (is_phase_v3) {
        const bool ok = g_ai_mask_valid.load(std::memory_order_acquire) &&
                        g_ai_mask_count == n &&
                        g_ai_mask_data_ptr == ai_data &&
                        g_ai_mask_first_item == ai_data[0] &&
                        g_ai_mask_last_item == ai_data[n - 1u];
        if (!ok) {
            g_ai_mask_valid.store(false, std::memory_order_release);
        }
        return ok;
    }

    g_ai_mask_valid.store(false, std::memory_order_release);
    g_ai_mask_count      = n;
    g_ai_mask_data_ptr   = ai_data;
    g_ai_mask_first_item = ai_data[0];
    g_ai_mask_last_item  = ai_data[n - 1u];
    if (!g_gamestate_slot || !g_off_gs_countries || !g_off_country_is_major ||
        !g_off_gs_ai_flag_a || !g_off_gs_ai_flag_b) {
        return false;
    }

    const uint8_t* const gs = *g_gamestate_slot;
    const uint8_t* const* countries = nullptr;
    int32_t ctry_cnt = 0;
    if (!SafeReadCountryArray(gs, countries, ctry_cnt)) {
        return false;
    }
    const uint8_t* gs_ai_a = nullptr;
    const uint8_t* gs_ai_b = nullptr;
    int32_t gs_ai_a_cnt = 0;
    int32_t gs_ai_b_cnt = 0;
    if (!SafeReadGsAiFlagArrays(gs, g_off_gs_ai_flag_a, g_off_gs_ai_flag_b,
                                gs_ai_a, gs_ai_a_cnt, gs_ai_b, gs_ai_b_cnt)) {
        return false;
    }

    if (g_bridge_gs != gs) {
        g_bridge_kind = AiCountryBridgeKind::Unresolved;
        g_bridge_off  = 0u;
        g_bridge_gs   = nullptr;
        g_ai_to_ctry_idx.clear();
    }

    if (g_bridge_kind == AiCountryBridgeKind::Unresolved) {
        if (!ProveAiCountryBridge(gs, countries, ctry_cnt, ai_data, n)) {
            return false;
        }
    }
    if (g_bridge_kind == AiCountryBridgeKind::Failed) {
        return false;
    }

    // Build deterministic per-country war & warring-faction snapshot for this tick (O(ctry_cnt * rels), ~5us)
    uint8_t war_flags[kMaxTrackedCountries]{};
    uint64_t warring_factions[64]{};
    uint32_t warring_faction_cnt = 0u;
    uint32_t world_war_ctrys = 0u;
    std::unordered_map<uintptr_t, uint32_t> ptr_to_idx;
    if (g_bridge_kind == AiCountryBridgeKind::AiToCtry) {
        ptr_to_idx.reserve(static_cast<size_t>(ctry_cnt) * 2u);
    } else {
        g_ai_to_ctry_idx.clear();
        g_ai_to_ctry_idx.reserve(static_cast<size_t>(ctry_cnt) * 2u);
    }

    for (int32_t c = 0; c < ctry_cnt; ++c) {
        const uint8_t* const cp = countries[c];
        if (!cp) continue;
        bool at_war = true;
        SafeCountryIsAtWar(cp, at_war);
        if (at_war) {
            war_flags[c] = 1u;
            ++world_war_ctrys;
            uint64_t fac = 0ULL;
            if (SafeCountryFaction(cp, fac) && fac != 0ULL && warring_faction_cnt < 64u) {
                bool dup = false;
                for (uint32_t f = 0u; f < warring_faction_cnt; ++f) {
                    if (warring_factions[f] == fac) { dup = true; break; }
                }
                if (!dup) warring_factions[warring_faction_cnt++] = fac;
            }
        }
        if (g_bridge_kind == AiCountryBridgeKind::AiToCtry) {
            ptr_to_idx.emplace(reinterpret_cast<uintptr_t>(cp), static_cast<uint32_t>(c));
        } else {
            uintptr_t ai_ptr = 0u;
            if (SafeReadPtr(cp, g_bridge_off, ai_ptr) && ai_ptr != 0u) {
                g_ai_to_ctry_idx.emplace(ai_ptr, static_cast<uint32_t>(c));
            }
        }
    }

    const int32_t game_day = ReadDeterministicGameDay();
    if (game_day != g_ai_last_day) {
        g_ai_last_day     = game_day;
        g_ai_day_sub_hour = 0u;
    }
    const uint32_t sub_hour = g_ai_day_sub_hour++;

    const uint32_t words = (n + 63u) / 64u;
    std::memset(g_ai_run_mask, 0, static_cast<size_t>(words) * sizeof(uint64_t));

    uint64_t exec_cnt = 0u;
    uint64_t skip_drowsy = 0u;
    uint64_t skip_deep = 0u;

    for (uint32_t i = 0u; i < n; ++i) {
        bool run_this = true;
        AiSleepTier tier = AiSleepTier::Awake;
        const auto* ai_p = static_cast<const uint8_t*>(ai_data[i]);
        uint32_t ctry_idx = UINT32_MAX;

        if (ai_p) {
            if (g_bridge_kind == AiCountryBridgeKind::AiToCtry) {
                uintptr_t cp_raw = 0u;
                if (SafeReadPtr(ai_p, g_bridge_off, cp_raw)) {
                    auto it = ptr_to_idx.find(cp_raw);
                    if (it != ptr_to_idx.end()) ctry_idx = it->second;
                }
            } else {
                auto it = g_ai_to_ctry_idx.find(reinterpret_cast<uintptr_t>(ai_p));
                if (it != g_ai_to_ctry_idx.end()) ctry_idx = it->second;
            }
        }

        if (ctry_idx < static_cast<uint32_t>(ctry_cnt) && countries[ctry_idx] != nullptr) {
            const uint8_t* const cp = countries[ctry_idx];
            uint8_t is_major_b = 1u;
            uint8_t ai_a_b     = 0u;
            uint8_t ai_b_b     = 1u;
            // Exact parity with HOI4 CGameState::IsAI:
            //   is_ai = (idx < size_a && idx < size_b && arr_a[idx] != 0 && arr_b[idx] == 0)
            if (ctry_idx < static_cast<uint32_t>(gs_ai_a_cnt) &&
                ctry_idx < static_cast<uint32_t>(gs_ai_b_cnt) &&
                SafeReadU8(cp, g_off_country_is_major, is_major_b) &&
                SafeReadU8(gs_ai_a, ctry_idx, ai_a_b) &&
                SafeReadU8(gs_ai_b, ctry_idx, ai_b_b)) {
                CountrySleepInput in{};
                in.country_idx        = ctry_idx;
                in.is_ai              = (ai_a_b != 0u && ai_b_b == 0u);
                in.is_major           = (is_major_b != 0u);
                in.is_at_war          = (war_flags[ctry_idx] != 0u);
                in.is_allied_with_war = (!in.is_at_war && !in.is_major && in.is_ai && world_war_ctrys > 0u)
                    ? SafeCountryIsAlliedWithWar(cp, war_flags, ctry_cnt, warring_factions, warring_faction_cnt)
                    : false;
                run_this = g_ai_engine.EvaluateCountry(in, game_day, sub_hour, world_war_ctrys, n, &tier);
            }
        }

        if (run_this) {
            g_ai_run_mask[i >> 6] |= (1ULL << (i & 63u));
            ++exec_cnt;
        } else if (tier == AiSleepTier::Drowsy) {
            ++skip_drowsy;
        } else {
            ++skip_deep;
        }
    }

    g_last_world_war_ctrys.store(world_war_ctrys, std::memory_order_relaxed);
    g_last_effective_deep_div.store(g_ai_engine.ComputeEffectiveDeepDivisor(world_war_ctrys, n), std::memory_order_relaxed);
    g_stat_ai_ticks.fetch_add(1u, std::memory_order_relaxed);
    g_stat_ai_exec.fetch_add(exec_cnt, std::memory_order_relaxed);
    g_stat_ai_skip_drowsy.fetch_add(skip_drowsy, std::memory_order_relaxed);
    g_stat_ai_skip_deep.fetch_add(skip_deep, std::memory_order_relaxed);

    g_ai_mask_valid.store(true, std::memory_order_release);
    return true;
}

bool ShouldRunAiDispatchIndex(uint32_t idx, bool /*is_phase_v3*/) noexcept {
    if (!g_ai_mask_valid.load(std::memory_order_acquire) || idx >= g_ai_mask_count) return true;
    return ((g_ai_run_mask[idx >> 6] >> (idx & 63u)) & 1ULL) != 0ULL;
}

void FinishAiDispatchMask(bool is_phase_v3) noexcept {
    if (is_phase_v3) {
        g_ai_mask_valid.store(false, std::memory_order_release);
    }
}

// ============================================================================
// Supply Decimation Live Callback
// ============================================================================

bool ShouldExecuteSupplyUpdate(uint8_t bIncremental) noexcept {
    if (!g_supply_decim_active.load(std::memory_order_acquire)) {
        return true;
    }
    const bool run = g_supply_engine.ShouldExecute(bIncremental, ReadDeterministicGameDay());
    if (run) {
        g_stat_supply_run.fetch_add(1u, std::memory_order_relaxed);
    } else {
        g_stat_supply_skip.fetch_add(1u, std::memory_order_relaxed);
    }
    return run;
}

// ============================================================================
// Offline Unit Tests
// ============================================================================

bool RunTier2UnitTests() {
    // 1. Canonical config hash & vanilla-disabled invariants
    {
        Tier2Config off{};
        off.enabled = false;
        off.dynamic_ai_sleep = true;
        off.defines_preset = 2u;
        off.supply_interval_hours = 6u;
        if (off.IsAnyBreakingActive() || off.NeedsVirtualDefinesFile() || ComputeTier2ConfigHash(off) != 0u) {
            printf("[FAIL] Tier2: disabled master switch must produce hash=0 and no VFS file\n");
            return false;
        }

        Tier2Config empty_on{};
        empty_on.enabled = true;
        empty_on.checksum_guard = true;
        empty_on.dynamic_ai_sleep = false;
        empty_on.defines_preset = 0u;
        empty_on.supply_interval_hours = 1u;
        if (empty_on.IsAnyBreakingActive() || empty_on.NeedsVirtualDefinesFile() || ComputeTier2ConfigHash(empty_on) != 0u) {
            printf("[FAIL] Tier2: enabled with all sub-options vanilla must remain hash=0\n");
            return false;
        }

        // Canonicalization invariance: ai_sleep_divisor/wake_days ignored when dynamic_ai_sleep==false
        Tier2Config a{};
        a.enabled = true;
        a.dynamic_ai_sleep = false;
        a.ai_sleep_divisor = 2u;
        a.ai_sleep_wake_days = 7u;
        a.defines_preset = 1u;
        a.supply_interval_hours = 4u;

        Tier2Config b = a;
        b.ai_sleep_divisor = 8u;
        b.ai_sleep_wake_days = 30u;
        if (ComputeTier2ConfigHash(a) != ComputeTier2ConfigHash(b) || ComputeTier2ConfigHash(a) == 0u) {
            printf("[FAIL] Tier2: unused ai_sleep params must not change canonical config hash\n");
            return false;
        }

        // Known cross-language vector (must match C# Tier2BreakingConfigTests bit-for-bit!)
        Tier2Config vec{};
        vec.enabled               = true;
        vec.checksum_guard        = true;
        vec.dynamic_ai_sleep      = true;
        vec.ai_sleep_divisor      = 4u;
        vec.ai_sleep_wake_days    = 14u;
        vec.ai_strategy_sleep     = 1u;
        vec.defines_preset        = 1u;
        vec.supply_interval_hours = 4u;
        const std::string canon = BuildCanonicalConfigString(vec);
        if (canon != "ai_sleep=1;ai_sleep_div=4;ai_sleep_wake=14;ai_strat=1;defines=1;supply_interval=4;") {
            printf("[FAIL] Tier2: canonical string mismatch: %s\n", canon.c_str());
            return false;
        }
        const uint32_t h_vec = ComputeTier2ConfigHash(vec);
        if (h_vec != 0xC6E50A7Au) {
            printf("[FAIL] Tier2: cross-language FNV-1a hash mismatch (got 0x%08X, expected 0xC6E50A7A)\n", h_vec);
            return false;
        }
        char hex_vec[12]{};
        FormatConfigHashHex(h_vec, hex_vec);

        const std::string lua = BuildVirtualDefinesLua(vec);
        if (lua.find("NDefines.NGame.CHECKSUM_SALT = (NDefines.NGame.CHECKSUM_SALT or \"\") .. \"_HPA2_") == std::string::npos ||
            lua.find(hex_vec) == std::string::npos ||
            lua.find("NDefines.NAI.WANTED_UNITS_MAX_WANTED_CAP = 300") == std::string::npos) {
            printf("[FAIL] Tier2: virtual defines lua missing salt/hash/balanced defines\n");
            return false;
        }

        const std::string strat1 = BuildVirtualAiStrategyTxt(vec);
        if (strat1.find("hpa_tier2_peace_minor_military_sleep") == std::string::npos ||
            strat1.find("abort_when_not_enabled = yes") == std::string::npos ||
            strat1.find("type = front_unit_request") == std::string::npos ||
            strat1.find("type = build_army") == std::string::npos ||
            strat1.find("hpa_tier2_peace_major_unit_freeze") != std::string::npos) {
            printf("[FAIL] Tier2: virtual ai_strategy mode 1 content mismatch\n");
            return false;
        }
        Tier2Config vec_s2 = vec;
        vec_s2.ai_strategy_sleep = 2u;
        const std::string strat2 = BuildVirtualAiStrategyTxt(vec_s2);
        if (strat2.find("hpa_tier2_peace_major_unit_freeze") == std::string::npos ||
            strat2.find("threat < 0.25") == std::string::npos) {
            printf("[FAIL] Tier2: virtual ai_strategy mode 2 missing major unit freeze\n");
            return false;
        }

        // Changing any single option must change the hash
        Tier2Config vec2 = vec;
        vec2.supply_interval_hours = 6u;
        if (ComputeTier2ConfigHash(vec2) == h_vec || ComputeTier2ConfigHash(vec_s2) == h_vec) {
            printf("[FAIL] Tier2: distinct config collided on hash\n");
            return false;
        }
    }

    // 2. Dynamic AI Sleep determinism, instant war wake, post-war hysteresis, world-load escalation
    {
        Tier2Config cfg{};
        cfg.enabled            = true;
        cfg.dynamic_ai_sleep   = true;
        cfg.ai_sleep_divisor   = 4u;
        cfg.ai_sleep_wake_days = 14u;

        DynamicAiSleepEngine eng;
        eng.Configure(cfg);

        // Major & Human player must NEVER sleep
        CountrySleepInput player{ 1u, false, false, false, false };
        CountrySleepInput major{  2u, true,  true,  false, false };
        for (uint32_t h = 0u; h < 24u; ++h) {
            AiSleepTier t1{}, t2{};
            if (!eng.EvaluateCountry(player, 100, h, 20u, 130u, &t1) || t1 != AiSleepTier::Awake) {
                printf("[FAIL] Tier2 AI-Sleep: human player slept\n");
                return false;
            }
            if (!eng.EvaluateCountry(major, 100, h, 20u, 130u, &t2) || t2 != AiSleepTier::Awake) {
                printf("[FAIL] Tier2 AI-Sleep: major country slept\n");
                return false;
            }
        }

        // Isolated peaceful minor in peacetime (world_war=0, active_ai=60) -> deep_div = 4 -> 6/24 runs
        CountrySleepInput minor{ 10u, true, false, false, false };
        uint32_t peace_runs = 0u;
        for (uint32_t h = 0u; h < 24u; ++h) {
            AiSleepTier t{};
            if (eng.EvaluateCountry(minor, 100, h, 0u, 60u, &t)) ++peace_runs;
            if (t != AiSleepTier::DeepSleep) {
                printf("[FAIL] Tier2 AI-Sleep: expected DeepSleep for isolated peaceful minor\n");
                return false;
            }
        }
        if (peace_runs != 6u) {
            printf("[FAIL] Tier2 AI-Sleep: expected 6/24 peace runs (div=4), got %u\n", peace_runs);
            return false;
        }

        // WWII dynamic escalation (world_war=14 -> deep_div=8 -> 3/24 runs)
        uint32_t ww2_runs = 0u;
        for (uint32_t h = 0u; h < 24u; ++h) {
            if (eng.EvaluateCountry(minor, 100, h, 14u, 100u, nullptr)) ++ww2_runs;
        }
        if (ww2_runs != 3u) {
            printf("[FAIL] Tier2 AI-Sleep: expected 3/24 WWII escalated runs (div=8), got %u\n", ww2_runs);
            return false;
        }

        // Allied to warring country -> Drowsy (div=2 -> 12/24 runs)
        CountrySleepInput allied_minor{ 11u, true, false, false, true };
        uint32_t drowsy_runs = 0u;
        for (uint32_t h = 0u; h < 24u; ++h) {
            AiSleepTier t{};
            if (eng.EvaluateCountry(allied_minor, 100, h, 14u, 100u, &t)) ++drowsy_runs;
            if (t != AiSleepTier::Drowsy) {
                printf("[FAIL] Tier2 AI-Sleep: expected Drowsy for war-allied minor\n");
                return false;
            }
        }
        if (drowsy_runs != 12u) {
            printf("[FAIL] Tier2 AI-Sleep: expected 12/24 drowsy runs (div=2), got %u\n", drowsy_runs);
            return false;
        }

        // Instant wake upon entering war + 14-day hysteresis after peace
        CountrySleepInput minor_war = minor;
        minor_war.is_at_war = true;
        AiSleepTier tw{};
        if (!eng.EvaluateCountry(minor_war, 200, 5u, 14u, 100u, &tw) || tw != AiSleepTier::Awake) {
            printf("[FAIL] Tier2 AI-Sleep: minor failed to wake immediately on war\n");
            return false;
        }
        // Day 210 (within 14-day hysteresis: wake_until=214) -> must still be Awake even at peace
        if (!eng.EvaluateCountry(minor, 210, 5u, 14u, 100u, &tw) || tw != AiSleepTier::Awake) {
            printf("[FAIL] Tier2 AI-Sleep: minor slept prematurely during post-war hysteresis\n");
            return false;
        }
        // Day 215 (past hysteresis) -> returns to DeepSleep
        eng.EvaluateCountry(minor, 215, 5u, 14u, 100u, &tw);
        if (tw != AiSleepTier::DeepSleep) {
            printf("[FAIL] Tier2 AI-Sleep: minor did not re-enter DeepSleep after hysteresis\n");
            return false;
        }
    }

    // 3. Supply Decimator: full reset & session-init & topology dirty safety + deterministic 1/N skipping
    {
        SupplyDecimatorEngine sup;
        sup.Configure(4u);
        // First incremental call in session MUST execute (init safety)
        if (!sup.ShouldExecute(1u, 10)) {
            printf("[FAIL] Tier2 Supply: first call in session must execute\n");
            return false;
        }
        // Slots 1,2,3 on day 10 -> skip, skip, skip; slot 4 -> run
        if (sup.ShouldExecute(1u, 10) || sup.ShouldExecute(1u, 10) || sup.ShouldExecute(1u, 10)) {
            printf("[FAIL] Tier2 Supply: slots 1..3 should skip under interval=4\n");
            return false;
        }
        if (!sup.ShouldExecute(1u, 10)) {
            printf("[FAIL] Tier2 Supply: slot 4 should execute under interval=4\n");
            return false;
        }
        // Full reset (bIncremental==0) MUST always execute even on non-aligned slot
        if (!sup.ShouldExecute(0u, 10)) {
            printf("[FAIL] Tier2 Supply: full reset (bIncremental==0) must never skip\n");
            return false;
        }
        // Topology dirty MUST force immediate execution
        sup.NotifyTopologyDirty();
        if (!sup.ShouldExecute(1u, 10)) {
            printf("[FAIL] Tier2 Supply: topology dirty must force execution\n");
            return false;
        }
    }

    // 4. Multi-file VFS (defines + ai_strategy) read / seek / stat / enumerate clone lifecycle
    {
        hoi4_sigs::ResolvedSigs dummy_sigs{};
        Tier2Config cfg{};
        cfg.enabled = true;
        cfg.checksum_guard = true;
        cfg.ai_strategy_sleep = 1u;
        cfg.defines_preset = 1u;
        InitTier2(0u, dummy_sigs, cfg);

        const char* def_vname = GetVirtualFileNameForDir("common/defines");
        const char* str_vname = GetVirtualFileNameForDir("/Common\\AI_Strategy/");
        if (!IsVfsOverlayActive() ||
            !def_vname || std::strcmp(def_vname, "zz_hpa_tier2.lua") != 0 ||
            !str_vname || std::strcmp(str_vname, "zz_hpa_tier2_ai_sleep.txt") != 0 ||
            GetVirtualFileNameForDir("common/units") != nullptr ||
            !IsVirtualVfsPath("common/defines/zz_hpa_tier2.lua") ||
            !IsVirtualVfsPath("\\COMMON\\DEFINES\\ZZ_HPA_TIER2.LUA") ||
            !IsVirtualVfsPath("common/ai_strategy/zz_hpa_tier2_ai_sleep.txt") ||
            !IsVirtualVfsPath("/COMMON\\AI_STRATEGY\\ZZ_HPA_TIER2_AI_SLEEP.TXT")) {
            printf("[FAIL] Tier2 VFS: multi-file path normalization mismatch\n");
            ShutdownTier2();
            return false;
        }

        // Verify virtual ai_strategy file stat & read
        PhysfsStat3 st_strat{};
        if (VfsStat("common/ai_strategy/zz_hpa_tier2_ai_sleep.txt", &st_strat) != 1 || st_strat.filesize <= 0) {
            printf("[FAIL] Tier2 VFS: ai_strategy VfsStat failed\n");
            ShutdownTier2();
            return false;
        }
        void* hs = VfsOpenRead("common/ai_strategy/zz_hpa_tier2_ai_sleep.txt");
        if (!hs || !IsVirtualReadHandle(hs) || VfsFileLength(hs) != st_strat.filesize) {
            printf("[FAIL] Tier2 VFS: ai_strategy VfsOpenRead failed\n");
            if (hs) VfsClose(hs);
            ShutdownTier2();
            return false;
        }
        std::string strat_buf(static_cast<size_t>(st_strat.filesize), '\0');
        if (VfsReadBytes(hs, strat_buf.data(), static_cast<uint64_t>(st_strat.filesize)) != st_strat.filesize ||
            strat_buf.find("hpa_tier2_peace_minor_military_sleep") == std::string::npos ||
            VfsEof(hs) != 1 || VfsClose(hs) != 1) {
            printf("[FAIL] Tier2 VFS: ai_strategy read/eof/close failed\n");
            ShutdownTier2();
            return false;
        }

        // Verify enumerateFiles clone for common/ai_strategy
        {
            char s0[] = "default.txt";
            char* orig_s[2] = { s0, nullptr };
            char** cloned_s = VfsCloneEnumFilesWithVirtual("common/ai_strategy", orig_s);
            if (!cloned_s || !cloned_s[0] || !cloned_s[1] || cloned_s[2] != nullptr ||
                std::strcmp(cloned_s[0], "default.txt") != 0 ||
                std::strcmp(cloned_s[1], "zz_hpa_tier2_ai_sleep.txt") != 0 ||
                !VfsTryFreeClonedEnumList(cloned_s)) {
                printf("[FAIL] Tier2 VFS: ai_strategy VfsCloneEnumFilesWithVirtual mismatch\n");
                if (cloned_s) VfsTryFreeClonedEnumList(cloned_s);
                ShutdownTier2();
                return false;
            }
        }

        PhysfsStat3 st{};
        if (VfsStat("common/defines/zz_hpa_tier2.lua", &st) != 1 || st.filesize <= 0 || st.filetype != 0 || st.readonly != 1) {
            printf("[FAIL] Tier2 VFS: VfsStat failed\n");
            ShutdownTier2();
            return false;
        }

        void* h = VfsOpenRead("common/defines/zz_hpa_tier2.lua");
        if (!h || !IsVirtualReadHandle(h)) {
            printf("[FAIL] Tier2 VFS: VfsOpenRead failed\n");
            ShutdownTier2();
            return false;
        }
        const int64_t flen = VfsFileLength(h);
        if (flen != st.filesize) {
            printf("[FAIL] Tier2 VFS: length mismatch\n");
            VfsClose(h);
            ShutdownTier2();
            return false;
        }
        std::string read_buf(static_cast<size_t>(flen), '\0');
        const int64_t n1 = VfsReadBytes(h, read_buf.data(), 32u);
        const int64_t n2 = VfsReadBytes(h, read_buf.data() + 32u, static_cast<uint64_t>(flen - 32));
        if (n1 != 32 || n2 != flen - 32 || VfsEof(h) != 1 || VfsTell(h) != flen) {
            printf("[FAIL] Tier2 VFS: read/tell/eof mismatch\n");
            VfsClose(h);
            ShutdownTier2();
            return false;
        }
        if (!VfsSeek(h, 0u) || VfsEof(h) != 0 || VfsTell(h) != 0) {
            printf("[FAIL] Tier2 VFS: seek(0) failed\n");
            VfsClose(h);
            ShutdownTier2();
            return false;
        }
        if (VfsClose(h) != 1 || IsVirtualReadHandle(h)) {
            printf("[FAIL] Tier2 VFS: close failed\n");
            ShutdownTier2();
            return false;
        }

        // Enum list cloning + free tracking
        char s0[] = "00_defines.lua";
        char* orig_arr[2] = { s0, nullptr };
        char** cloned = VfsCloneEnumFilesWithVirtual("common/defines", orig_arr);
        if (!cloned || !cloned[0] || !cloned[1] || cloned[2] != nullptr ||
            std::strcmp(cloned[0], "00_defines.lua") != 0 ||
            std::strcmp(cloned[1], "zz_hpa_tier2.lua") != 0) {
            printf("[FAIL] Tier2 VFS: VfsCloneEnumFilesWithVirtual mismatch\n");
            if (cloned) VfsTryFreeClonedEnumList(cloned);
            ShutdownTier2();
            return false;
        }
        if (!VfsTryFreeClonedEnumList(cloned) || VfsTryFreeClonedEnumList(cloned)) {
            printf("[FAIL] Tier2 VFS: VfsTryFreeClonedEnumList mismatch\n");
            ShutdownTier2();
            return false;
        }

        ShutdownTier2();
    }

    // 5. E2E Runtime 0-RVA Bridge Prover + PrepareAiDispatchMask (both AiToCtry and CtryToAi layouts)
    {
        constexpr uint32_t kOffGsCtry = 0x310u;
        constexpr uint32_t kOffGsAiA  = 0x370u;
        constexpr uint32_t kOffGsAiB  = 0x388u;
        constexpr uint32_t kOffMajor  = 0x145Au;
        constexpr int32_t  kCount     = 6;

        std::vector<uint8_t> gs_buf(0x400u, 0u);
        std::vector<uint8_t> gs_ai_a(kCount, 1u); // all valid AI-capable
        std::vector<uint8_t> gs_ai_b(kCount, 0u); // 0 = AI, 1 = human controlled
        gs_ai_b[0] = 1u; // c==0 human player
        std::vector<std::vector<uint8_t>> ctrys(kCount);
        std::vector<std::vector<uint8_t>> ais(kCount);
        std::vector<uint8_t*> ctry_ptrs(kCount, nullptr);
        std::vector<void*>    ai_ptrs(kCount, nullptr);

        // Synthetic diplomacy + war object for country 2 (at war, faction 0xFAC1)
        std::vector<uint8_t> war_obj(0x60u, 0u);
        war_obj[0x49] = 0u; // active war
        std::vector<uint8_t> war_rel(0x300u, 0u);
        *reinterpret_cast<uint8_t**>(war_rel.data() + 0x2E8u) = war_obj.data();
        std::vector<uint8_t*> war_rels_arr(kCount, nullptr);
        war_rels_arr[0] = war_rel.data();
        std::vector<uint8_t> war_dip(0x300u, 0u);
        *reinterpret_cast<uint8_t***>(war_dip.data() + 0x08u) = war_rels_arr.data();
        *reinterpret_cast<int32_t*>(war_dip.data() + 0x14u)   = kCount;
        *reinterpret_cast<uint64_t*>(war_dip.data() + 0x2D8u) = 0xFAC1ULL;

        // Country 3: peaceful minor in SAME faction (0xFAC1) as warring country 2 -> must classify as Drowsy
        std::vector<uint8_t> fac_dip(0x300u, 0u);
        *reinterpret_cast<uint64_t*>(fac_dip.data() + 0x2D8u) = 0xFAC1ULL;

        // Country 4: peaceful minor with ONLY embargo (+0x260/+0x268) against warring country 2 -> must NOT be Drowsy
        std::vector<uint8_t> emb_rel(0x300u, 0u);
        *reinterpret_cast<uint64_t*>(emb_rel.data() + 0x260u) = 1ULL;
        *reinterpret_cast<uint64_t*>(emb_rel.data() + 0x268u) = 1ULL;
        std::vector<uint8_t*> emb_rels_arr(kCount, nullptr);
        emb_rels_arr[2] = emb_rel.data();
        std::vector<uint8_t> emb_dip(0x300u, 0u);
        *reinterpret_cast<uint8_t***>(emb_dip.data() + 0x08u) = emb_rels_arr.data();
        *reinterpret_cast<int32_t*>(emb_dip.data() + 0x14u)   = kCount;

        for (int32_t c = 0; c < kCount; ++c) {
            ctrys[c].assign(0x1600u, 0u);
            ais[c].assign(0x100u, 0u);
            ctry_ptrs[c] = ctrys[c].data();
            ai_ptrs[c]   = ais[c].data();
            // Store CCountry* at ai + 0x28 (tests Strategy 1: AiToCtry)
            *reinterpret_cast<uint8_t**>(ais[c].data() + 0x28u) = ctrys[c].data();
            ctrys[c][kOffMajor] = (c == 1) ? 1u : 0u; // c==1 major AI
        }
        // c==2 at war, c==3 same faction as c==2, c==4 embargo only
        *reinterpret_cast<uint8_t**>(ctrys[2].data() + 0xF88u) = war_dip.data();
        *reinterpret_cast<uint8_t**>(ctrys[3].data() + 0xF88u) = fac_dip.data();
        *reinterpret_cast<uint8_t**>(ctrys[4].data() + 0xF88u) = emb_dip.data();

        *reinterpret_cast<uint8_t***>(gs_buf.data() + kOffGsCtry)        = ctry_ptrs.data();
        *reinterpret_cast<int32_t*>(gs_buf.data() + kOffGsCtry + 0x0Cu)  = kCount;
        *reinterpret_cast<uint8_t**>(gs_buf.data() + kOffGsAiA)          = gs_ai_a.data();
        *reinterpret_cast<int32_t*>(gs_buf.data() + kOffGsAiA + 0x0Cu)   = kCount;
        *reinterpret_cast<uint8_t**>(gs_buf.data() + kOffGsAiB)          = gs_ai_b.data();
        *reinterpret_cast<int32_t*>(gs_buf.data() + kOffGsAiB + 0x0Cu)   = kCount;

        const uint8_t* fake_gs_ptr = gs_buf.data();
        int32_t fake_day = 500;

        // Bind directly to synthetic memory
        hoi4_sigs::ResolvedSigs s{};
        s.off_gs_countries     = kOffGsCtry;
        s.off_country_is_major = kOffMajor;
        s.off_gs_ai_flag_a     = kOffGsAiA;
        s.off_gs_ai_flag_b     = kOffGsAiB;

        Tier2Config cfg{};
        cfg.enabled          = true;
        cfg.dynamic_ai_sleep = true;
        cfg.ai_sleep_divisor = 4u;
        cfg.ai_sleep_wake_days = 14u;

        InitTier2(0u, s, cfg);
        g_gamestate_slot = &fake_gs_ptr;
        g_score_day_ptr  = &fake_day;
        g_ai_sleep_active.store(true, std::memory_order_release);

        if (!PrepareAiDispatchMask(ai_ptrs.data(), static_cast<uint32_t>(kCount), false)) {
            printf("[FAIL] Tier2 E2E: PrepareAiDispatchMask failed to prove AiToCtry bridge\n");
            ShutdownTier2();
            return false;
        }
        // Player (0), Major (1), At-War (2) MUST always run!
        if (!ShouldRunAiDispatchIndex(0u, false) ||
            !ShouldRunAiDispatchIndex(1u, false) ||
            !ShouldRunAiDispatchIndex(2u, false)) {
            printf("[FAIL] Tier2 E2E: Player/Major/At-War country was skipped!\n");
            ShutdownTier2();
            return false;
        }
        // Phase v[3] must reuse the exact same mask as phase v[2]
        if (!PrepareAiDispatchMask(ai_ptrs.data(), static_cast<uint32_t>(kCount), true)) {
            printf("[FAIL] Tier2 E2E: phase v[3] failed to reuse phase v[2] mask\n");
            ShutdownTier2();
            return false;
        }
        for (uint32_t i = 0u; i < static_cast<uint32_t>(kCount); ++i) {
            if (ShouldRunAiDispatchIndex(i, false) != ShouldRunAiDispatchIndex(i, true)) {
                printf("[FAIL] Tier2 E2E: phase v[2]/v[3] mask mismatch at %u\n", i);
                ShutdownTier2();
                return false;
            }
        }
        // Phase v[3] mismatch (different count) MUST invalidate stale mask and fail open (all run)
        if (PrepareAiDispatchMask(ai_ptrs.data(), static_cast<uint32_t>(kCount - 1), true)) {
            printf("[FAIL] Tier2 E2E: phase v[3] accepted mismatched count\n");
            ShutdownTier2();
            return false;
        }
        for (uint32_t i = 0u; i < static_cast<uint32_t>(kCount - 1); ++i) {
            if (!ShouldRunAiDispatchIndex(i, true)) {
                printf("[FAIL] Tier2 E2E: phase v[3] mismatch left stale mask active at %u\n", i);
                ShutdownTier2();
                return false;
            }
        }
        FinishAiDispatchMask(true);

        // Verify SafeCountryIsAlliedWithWar: faction mate (c==3) is allied, embargo-only (c==4) is not
        uint8_t wf[kCount]{};
        wf[2] = 1u;
        const uint64_t wfacs[1] = { 0xFAC1ULL };
        if (!SafeCountryIsAlliedWithWar(ctrys[3].data(), wf, kCount, wfacs, 1u) ||
            SafeCountryIsAlliedWithWar(ctrys[4].data(), wf, kCount, wfacs, 1u)) {
            printf("[FAIL] Tier2 E2E: SafeCountryIsAlliedWithWar faction/embargo classification mismatch\n");
            ShutdownTier2();
            return false;
        }

        // Verify Strategy 2 (CtryToAi) when ai no longer points to country, but country+0x1200 points to ai
        OnTier2SessionReset();
        for (int32_t c = 0; c < kCount; ++c) {
            *reinterpret_cast<uint8_t**>(ais[c].data() + 0x28u)    = nullptr;
            *reinterpret_cast<void**>(ctrys[c].data() + 0x1200u)   = ai_ptrs[c];
        }
        if (!PrepareAiDispatchMask(ai_ptrs.data(), static_cast<uint32_t>(kCount), false) ||
            g_bridge_kind != AiCountryBridgeKind::CtryToAi || g_bridge_off != 0x1200u) {
            printf("[FAIL] Tier2 E2E: Strategy 2 CtryToAi bridge prover failed\n");
            ShutdownTier2();
            return false;
        }
        FinishAiDispatchMask(true);

        g_gamestate_slot = nullptr;
        g_score_day_ptr  = nullptr;
        ShutdownTier2();
    }

    return true;
}

} // namespace hoi4_tier2
