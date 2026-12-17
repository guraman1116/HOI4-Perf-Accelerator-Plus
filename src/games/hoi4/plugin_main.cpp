#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "hoi4_version.h"
#include "hoi4_launch_config.h"
#include "hoi4_sigs.h"
#include "hoi4_startup.h"
#include "hoi4_save_accel.h"
#include "hoi4_mp_accel.h"
#include "hoi4_threadpool.h"
#include "hoi4_frame_gov.h"
#include "hoi4_telemetry.h"
#include "hoi4_avx2_kernels.h"
#include "hoi4_sim_accel.h"
#include "hoi4_collapse_accel.h"
#include "hoi4_kswi_jit.h"
#include "hoi4_tier2.h"
#include "hoi4_bench.h"
#include "cpu_features.h"
#include "os_tune.h"
#include "async_log.h"
#include "compat_shield.h"
#include "hook_util.h"
#include "slab_alloc.h"
#include "large_page_alloc.h"
#include "mimalloc.h"
#include "physfs_vfs_cache.h"
#include "zlib_ng_bridge.h"
#include "jit_x64.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

bool g_initialized = false;
char g_dll_dir[MAX_PATH]{};
char g_log_dir[hoi4_launch::LaunchConfig::kPathCap]{};
char g_pe_summary[256]{};
uint32_t g_log_ch = eng::log::kInvalidChannel;
ckit::vfs::PhysfsVfsCache* g_startup_vfs_cache = nullptr;

void ReclaimStartupVfsOnFirstTick() {
    hoi4_sim::SetCollapseMainThreadId(GetCurrentThreadId());
    hoi4_startup::OnFirstGameplayTick();
    if (g_startup_vfs_cache) {
        g_startup_vfs_cache->ReclaimAfterStartup();
    }
    ckit::vfs::DetachStartupSeqReadHintIat();
    ckit::vfs::DetachStartupFindFirstAccelIat();
}

void GetDllDirectory(HMODULE hMod, char* out, size_t out_sz) {
    char path[MAX_PATH]{};
    GetModuleFileNameA(hMod, path, MAX_PATH);
    char* slash = strrchr(path, '\\');
    if (slash) *(slash + 1) = '\0';
    else path[0] = '\0';
    strncpy_s(out, out_sz, path, _TRUNCATE);
}

void GetDllDirectoryW(HMODULE hMod, wchar_t* out, size_t out_sz) {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(hMod, path, MAX_PATH);
    wchar_t* slash = wcsrchr(path, L'\\');
    if (slash) *(slash + 1) = L'\0';
    else path[0] = L'\0';
    wcsncpy_s(out, out_sz, path, _TRUNCATE);
}

bool WideToAnsi(const wchar_t* src, char* dst, size_t dst_cap) noexcept {
    if (!dst || dst_cap == 0) return false;
    dst[0] = '\0';
    if (!src || !src[0]) return false;
    const int n = WideCharToMultiByte(CP_ACP, 0, src, -1, dst, static_cast<int>(dst_cap), nullptr, nullptr);
    return (n > 0 && dst[0] != '\0');
}

bool IsExistingFileW(const wchar_t* path) noexcept {
    if (!path || !path[0]) return false;
    const DWORD attrs = GetFileAttributesW(path);
    return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0u);
}

bool EnsureDirectoryRecursiveW(const wchar_t* raw_dir) noexcept {
    if (!raw_dir || !raw_dir[0]) return false;

    wchar_t path[hoi4_launch::LaunchConfig::kPathCap]{};
    size_t len = 0;
    while (raw_dir[len] != L'\0' && len + 1 < hoi4_launch::LaunchConfig::kPathCap) {
        path[len] = (raw_dir[len] == L'/') ? L'\\' : raw_dir[len];
        ++len;
    }
    path[len] = L'\0';

    while (len > 1 && path[len - 1] == L'\\') {
        if (len == 3 && path[1] == L':') break; // Keep drive root "C:\"
        path[--len] = L'\0';
    }
    if (len == 0) return false;

    DWORD attrs = GetFileAttributesW(path);
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u;
    }

    size_t idx = 0;
    if (len >= 2 && path[0] == L'\\' && path[1] == L'\\') {
        // UNC path: skip \\server\share\ prefix
        int slashes = 0;
        for (idx = 2; idx < len; ++idx) {
            if (path[idx] == L'\\' && ++slashes == 2) {
                ++idx;
                break;
            }
        }
    } else if (len >= 3 && path[1] == L':' && path[2] == L'\\') {
        idx = 3;
    }

    for (; idx < len; ++idx) {
        if (path[idx] == L'\\') {
            path[idx] = L'\0';
            CreateDirectoryW(path, nullptr);
            path[idx] = L'\\';
        }
    }
    CreateDirectoryW(path, nullptr);

    attrs = GetFileAttributesW(path);
    return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u);
}

void NormalizeDirTrailingSlashA(char* dir, size_t cap) noexcept {
    if (!dir || cap == 0 || !dir[0]) return;
    size_t len = std::strlen(dir);
    for (size_t i = 0; i < len; ++i) {
        if (dir[i] == '/') dir[i] = '\\';
    }
    if (dir[len - 1] != '\\' && len + 1 < cap) {
        dir[len] = '\\';
        dir[len + 1] = '\0';
    }
}

void LogLine(const char* msg) {
    if (g_log_ch != eng::log::kInvalidChannel) {
        eng::log::AppendLine(g_log_ch, msg);
    }
}

bool ReadIniBoolCompat(const char* sec, const char* new_key, const char* old_key, bool def, const char* ini) {
    constexpr UINT kMissing = 0x7FFFFFFFu;
    const UINT v_new = GetPrivateProfileIntA(sec, new_key, static_cast<INT>(kMissing), ini);
    if (v_new != kMissing) return v_new != 0u;
    const UINT v_old = GetPrivateProfileIntA(sec, old_key, static_cast<INT>(kMissing), ini);
    return (v_old != kMissing) ? (v_old != 0u) : def;
}

double ReadIniDouble(const char* sec, const char* key, double def, const char* ini) {
    char buf[64]{};
    const DWORD n = GetPrivateProfileStringA(sec, key, "", buf, static_cast<DWORD>(sizeof(buf)), ini);
    if (n == 0u || buf[0] == '\0') return def;
    char* end = nullptr;
    const double val = std::strtod(buf, &end);
    return (end && end != buf) ? val : def;
}

void InitPlugin(HMODULE hMod) {
    if (g_initialized) return;

    GetDllDirectory(hMod, g_dll_dir, sizeof(g_dll_dir));
    wchar_t wdir[MAX_PATH]{};
    GetDllDirectoryW(hMod, wdir, MAX_PATH);

    hoi4_launch::LaunchConfig launch_cfg{};
    hoi4_launch::ResolveLaunchConfig(wdir, launch_cfg);
    if (launch_cfg.is_clean) {
        // Double-guard: clean mode must emit zero logs and install zero hooks.
        return;
    }

    char ini[hoi4_launch::LaunchConfig::kPathCap]{};
    if (!IsExistingFileW(launch_cfg.config_path) ||
        !WideToAnsi(launch_cfg.config_path, ini, sizeof(ini))) {
        _snprintf_s(ini, sizeof(ini), _TRUNCATE, "%shoi4_perf_accel.ini", g_dll_dir);
    }

    if (!GetPrivateProfileIntA("general", "enabled", 1, ini)) {
        return;
    }

    uintptr_t hoi4_base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    if (!hoi4_base) return;

    // Only activate inside hoi4.exe (safety guard if placed in wrong directory)
    char host_path[MAX_PATH]{};
    GetModuleFileNameA(nullptr, host_path, MAX_PATH);
    const char* exe_name = strrchr(host_path, '\\');
    exe_name = exe_name ? (exe_name + 1) : host_path;
    if (_stricmp(exe_name, "hoi4.exe") != 0) {
        return;
    }

    g_initialized = true;

    strncpy_s(g_log_dir, sizeof(g_log_dir), g_dll_dir, _TRUNCATE);
    if (launch_cfg.log_dir[0] != L'\0' && EnsureDirectoryRecursiveW(launch_cfg.log_dir)) {
        char custom_log_dir[sizeof(g_log_dir)]{};
        if (WideToAnsi(launch_cfg.log_dir, custom_log_dir, sizeof(custom_log_dir))) {
            NormalizeDirTrailingSlashA(custom_log_dir, sizeof(custom_log_dir));
            strncpy_s(g_log_dir, sizeof(g_log_dir), custom_log_dir, _TRUNCATE);
        }
    }

    eng::log::InitAsyncLogger();
    char log_path[sizeof(g_log_dir) + 64]{};
    _snprintf_s(log_path, sizeof(log_path), _TRUNCATE, "%shoi4_perf_accel.log", g_log_dir);
    DeleteFileA(log_path);
    g_log_ch = eng::log::RegisterChannel(log_path);

    eng::os::InitOsTune();
    const bool avx2_active = hoi4_avx2::InitAvx2Dispatch();
    auto pe_id = eng::compat::InitCompatShield(hoi4_base, reinterpret_cast<uintptr_t>(hMod), "hoi4_perf_accel.dll");
    _snprintf_s(g_pe_summary, sizeof(g_pe_summary), _TRUNCATE,
                "hoi4.exe(img=0x%X, ts=0x%08X)", pe_id.size_of_image, pe_id.timestamp);

    char profile_a[hoi4_launch::LaunchConfig::kProfileCap]{};
    if (!WideToAnsi(launch_cfg.profile_name, profile_a, sizeof(profile_a))) {
        strncpy_s(profile_a, sizeof(profile_a), "default", _TRUNCATE);
    }

    char msg[1024];
    _snprintf_s(msg, sizeof(msg), _TRUNCATE,
                "[INIT] %s v%s | profile=%s | avx2=%d | ini=%s | %s | %s",
                HOI4_PERF_PRODUCT_NAME, HOI4_PERF_VERSION_STR,
                profile_a, avx2_active ? 1 : 0, ini,
                g_pe_summary, eng::os::GetTopologyInfo().summary);
    LogLine(msg);

    const uint8_t body_contract_mode = static_cast<uint8_t>(
        GetPrivateProfileIntA("general", "body_contract_mode", 1, ini));
    if (!hoi4_sigs::ResolveHoi4Sigs(hoi4_base, true, wdir, hoi4_sigs::g_sigs, body_contract_mode)) {
        LogLine("[ERR ] 0-RVA semantic resolution failed for hoi4.exe; plugin staying inactive.");
        eng::log::FlushAll();
        return;
    }

    const auto& s = hoi4_sigs::g_sigs;
    _snprintf_s(msg, sizeof(msg), _TRUNCATE,
                "[SIGS] Resolved in %.2fms (%s): w0(heap=0x%X wait=0x%X tick=0x%X) w1-3(mod=0x%X vm=0x%X/0x%X/0x%X arr8=%u sift=0x%X/0x%X air=0x%X sp=0x%X) w4-6(frust=0x%X sv=0x%X/0x%X trade=0x%X gauss=0x%X/0x%X rh24=0x%X a4=0x%X tree=0x%X mot=0x%X snd=0x%X usup=0x%X vclr=0x%X) w7-9(sqrt=0x%X memo=0x%X rsz=0x%X ref=0x%X/0x%X h8=0x%X ctrl=0x%X/0x%X dijk=0x%X/0x%X nav=0x%X/0x%X sres=0x%X hact=0x%X)",
                s.solve_ms, s.from_disk_cache ? "disk_cache" : "cold_0rva",
                s.rva_crt_heap_ptr, s.rva_task_wait, s.rva_hourly_tick,
                s.rva_modifier_get_value, s.rva_var_map_find, s.rva_varmap_get_or_ins, s.rva_varmap_try_emplace,
                s.array_insert_8_count, s.rva_supply_heap_sift, s.rva_supply_heap_sift2,
                s.rva_strategic_air_upd, s.rva_sparse_remove_all,
                s.rva_frustum_cull, s.rva_script_val_eval, s.rva_sv_formula_eval, s.rva_rel_can_trade,
                s.rva_gauss_series, s.rva_score_eval, s.rva_rh24_try_emplace, s.rva_arr4_push_back,
                s.rva_tree48_clear, s.rva_supply_motor_fac, s.rva_sound_fade_upd,
                s.rva_unit_supply_scan, s.rva_varmap_clear,
                s.rva_fixed_sqrt, s.rva_supply_memo_lookup, s.rva_arr4_resize,
                s.rva_missing_ref_lookup, s.rva_resource_calc, s.rva_heap8_sift_down,
                s.rva_state_ctrl_match, s.rva_tag_is_same,
                s.rva_supply_dijkstra1, s.rva_supply_dijkstra2,
                s.rva_naval_astar, s.rva_naval_can_traverse,
                s.rva_state_res_output, s.rva_has_active_res);
    LogLine(msg);
    if (s.body_contracts_checked > 0u) {
        if (s.body_contracts_slept > 0u) {
            _snprintf_s(msg, sizeof(msg), _TRUNCATE,
                        "[CONTRACT] Auto-sleep guard (mode=%u): %u/%u verified, %u safely sleeping [%s]",
                        static_cast<unsigned>(body_contract_mode),
                        s.body_contracts_checked - s.body_contracts_slept,
                        s.body_contracts_checked,
                        s.body_contracts_slept,
                        s.body_contract_slept_names);
        } else {
            _snprintf_s(msg, sizeof(msg), _TRUNCATE,
                        "[CONTRACT] Auto-sleep guard (mode=%u): %u/%u verified (0 slept)",
                        static_cast<unsigned>(body_contract_mode),
                        s.body_contracts_checked, s.body_contracts_checked);
        }
        LogLine(msg);
    }
    if (s.auto_wildcard_rescued > 0u) {
        _snprintf_s(msg, sizeof(msg), _TRUNCATE,
                    "[SIGS] AutoWildcard fallback active: auto_wildcard_rescued=%u",
                    s.auto_wildcard_rescued);
        LogLine(msg);
    }
    if (s.override_active) {
        _snprintf_s(msg, sizeof(msg), _TRUNCATE,
                    "[OVERRIDE] hoi4_overrides.json active: syms=%u offs=%u disabled=%u hash=0x%016llX%s%s%s",
                    s.override_syms_applied, s.override_offs_applied, s.override_disabled_count,
                    static_cast<unsigned long long>(s.override_hash),
                    s.override_summary[0] ? " [" : "",
                    s.override_summary,
                    s.override_summary[0] ? "]" : "");
        LogLine(msg);
    }

    auto sub_disabled = [](const char* primary, const char* alias = nullptr) noexcept -> bool {
        if (hoi4_sigs::IsSubsystemForceDisabled("all")) return true;
        if (primary && hoi4_sigs::IsSubsystemForceDisabled(primary)) return true;
        if (alias && hoi4_sigs::IsSubsystemForceDisabled(alias)) return true;
        return false;
    };

    const bool pin_hybrid = GetPrivateProfileIntA("threadpool", "pin_hybrid_cores", 1, ini) != 0;
    if (!sub_disabled("threadpool") && pin_hybrid && eng::os::IsAsymmetricTopology()) {
        eng::os::SteerSimThreadToPerfCores(true);
    }
    if (!sub_disabled("threadpool") &&
        GetPrivateProfileIntA("threadpool", "anti_bg_throttle", 1, ini) != 0 &&
        !eng::os::GetTopologyInfo().is_wine_proton) {
        eng::os::DisableBackgroundTimerThrottleAndBoostPriority();
    }

    bool slab_ok = false;
    if (!sub_disabled("slab", "mimalloc") &&
        GetPrivateProfileIntA("memory", "mimalloc_slab", 1, ini) != 0 &&
        s.rva_crt_heap_ptr && s.iat_heap_alloc && s.iat_heap_free && s.iat_heap_realloc && s.iat_heap_size) {
        eng::slab::SlabBinding bind{};
        bind.host_base            = hoi4_base;
        bind.host_name            = "hoi4.exe";
        bind.log_tag              = "hoi4";
        bind.rva_crt_heap_ptr     = s.rva_crt_heap_ptr;
        bind.rva_iat_heap_alloc   = s.iat_heap_alloc;
        bind.rva_iat_heap_free    = s.iat_heap_free;
        bind.rva_iat_heap_realloc = s.iat_heap_realloc;
        bind.rva_iat_heap_size    = s.iat_heap_size;
        if (engine_core::TryEnableLockMemoryPrivilege()) {
            mi_option_set(mi_option_allow_large_os_pages, 1);
        }
        slab_ok = eng::slab::InitSlabAllocator(bind, log_path);
    }

    // Auto-reclaimed to 0 MB RAM on the very first CHourlyTick!
    bool vfs_ok = false;
    bool seq_ok = false;
    bool ff_ok  = false;
    if (!sub_disabled("vfs", "startup") &&
        GetPrivateProfileIntA("loading", "startup_vfs_cache", 1, ini) != 0) {
        g_startup_vfs_cache = new ckit::vfs::PhysfsVfsCache();
        ckit::vfs::VfsPathPolicy pol{};
        char game_dir[MAX_PATH]{};
        strncpy_s(game_dir, sizeof(game_dir), host_path, _TRUNCATE);
        if (char* sl = strrchr(game_dir, '\\')) *(sl + 1) = '\0';
        pol.game_dir_lower     = game_dir;
        pol.workshop_marker    = "\\workshop\\content\\394360\\";
        pol.user_mod_marker    = "\\hearts of iron iv\\mod\\";
        pol.user_root_marker   = "\\hearts of iron iv\\";
        pol.allow_readonly_dds = true;
        g_startup_vfs_cache->Configure(pol);
        vfs_ok = ckit::vfs::InstallStartupFileAttrCacheIat(hoi4_base, g_startup_vfs_cache, true);
        if (GetPrivateProfileIntA("loading", "startup_seq_read_hint", 1, ini) != 0) {
            seq_ok = ckit::vfs::InstallStartupSeqReadHintIat(hoi4_base, g_startup_vfs_cache, true);
        }
        if (GetPrivateProfileIntA("loading", "startup_findfirst_accel", 1, ini) != 0) {
            ff_ok = ckit::vfs::InstallStartupFindFirstAccelIat(hoi4_base, g_startup_vfs_cache, true);
        }
    }

    // Install all inline hooks atomically inside a batch + W^X near pool
    eng::patch::InitNearPool(hoi4_base);
    eng::patch::BeginHookBatch();

    char host_exe_dir[MAX_PATH]{};
    strncpy_s(host_exe_dir, sizeof(host_exe_dir), host_path, _TRUNCATE);
    if (char* sl = strrchr(host_exe_dir, '\\')) *(sl + 1) = '\0';
    hoi4_startup::StartupAccelConfig st_cfg{};
    st_cfg.shader_disk_cache      = GetPrivateProfileIntA("loading", "shader_disk_cache", 1, ini) != 0;
    st_cfg.shader_lookup_cache    = GetPrivateProfileIntA("loading", "shader_lookup_cache", 1, ini) != 0;
    st_cfg.texture_neg_cache      = GetPrivateProfileIntA("loading", "texture_neg_cache", 1, ini) != 0;
    st_cfg.physfs_adaptive_buffer = GetPrivateProfileIntA("loading", "physfs_adaptive_buffer", 1, ini) != 0;
    st_cfg.buffered_file_logger   = GetPrivateProfileIntA("loading", "buffered_file_logger", 1, ini) != 0;
    st_cfg.startup_prefetch       = GetPrivateProfileIntA("loading", "startup_prefetch", 1, ini) != 0;
    st_cfg.dll_dir_a              = g_dll_dir;
    st_cfg.dll_dir_w              = wdir;
    st_cfg.host_exe_dir_a         = host_exe_dir;
    st_cfg.log_path_a             = log_path;
    st_cfg.pe_timestamp           = s.pe_timestamp;
    st_cfg.pe_size_of_image       = s.pe_size_of_image;
    st_cfg.vfs_cache              = g_startup_vfs_cache;
    const bool startup_ok = sub_disabled("startup")
        ? false
        : hoi4_startup::InitStartupAccel(hoi4_base, st_cfg);

    // Tier 2 Breaking Logic & Compatibility Options (all OFF by default = 100% vanilla bit-exact)
    hoi4_tier2::Tier2Config t2_cfg{};
    t2_cfg.enabled               = GetPrivateProfileIntA("tier2_breaking", "tier2_enabled", 0, ini) != 0;
    t2_cfg.checksum_guard        = GetPrivateProfileIntA("tier2_breaking", "tier2_checksum_guard", 1, ini) != 0;
    t2_cfg.dynamic_ai_sleep      = GetPrivateProfileIntA("tier2_breaking", "tier2_dynamic_ai_sleep", 0, ini) != 0;
    t2_cfg.ai_sleep_divisor      = static_cast<uint32_t>(GetPrivateProfileIntA("tier2_breaking", "tier2_ai_sleep_divisor", 4, ini));
    t2_cfg.ai_sleep_wake_days    = static_cast<uint32_t>(GetPrivateProfileIntA("tier2_breaking", "tier2_ai_sleep_wake_days", 14, ini));
    t2_cfg.ai_strategy_sleep     = static_cast<uint32_t>(GetPrivateProfileIntA("tier2_breaking", "tier2_ai_strategy_sleep", 0, ini));
    t2_cfg.defines_preset        = static_cast<uint32_t>(GetPrivateProfileIntA("tier2_breaking", "tier2_defines_preset", 0, ini));
    t2_cfg.supply_interval_hours = static_cast<uint32_t>(GetPrivateProfileIntA("tier2_breaking", "tier2_supply_interval_hours", 1, ini));
    const bool tier2_ok = sub_disabled("tier2")
        ? false
        : hoi4_tier2::InitTier2(hoi4_base, s, t2_cfg);

    // Zero-stutter asynchronous background save-commit pipeline (atomic temp + FlushFileBuffers + MoveFileExW)
    // Also owns unified PhysFS export hooks so Tier 2 virtual defines overlay never double-hooks PhysFS.
    hoi4_save::SaveAccelConfig save_cfg{};
    save_cfg.async_save_spool     = GetPrivateProfileIntA("saving", "async_save_spool", 1, ini) != 0;
    save_cfg.enable_tier2_vfs     = hoi4_tier2::IsVfsOverlayActive();
    save_cfg.skip_set_buffer_hook = startup_ok && st_cfg.physfs_adaptive_buffer;
    save_cfg.is_mp_active_fn      = &hoi4_frame::IsMpTransferRecentlyActive;
    const bool save_ok = sub_disabled("save")
        ? false
        : hoi4_save::InitSaveAccel(hoi4_base, save_cfg);

    // Multiplayer save-transfer v2 (low-burst init, RFC6298 RTT backoff, per-chunk early RTO, optional HPAZ Zstd)
    hoi4_mp::MpAccelConfig mp_cfg{};
    mp_cfg.enabled                = GetPrivateProfileIntA("mp_transfer", "mp_transfer_accel", 1, ini) != 0;
    mp_cfg.congestion_profile     = static_cast<uint32_t>(GetPrivateProfileIntA("mp_transfer", "mp_congestion_profile", 0, ini));
    const bool congested_def      = (mp_cfg.congestion_profile != 0u);
    mp_cfg.max_in_flight_chunks   = static_cast<uint32_t>(GetPrivateProfileIntA("mp_transfer", "mp_max_in_flight_chunks", congested_def ? 24 : 48, ini));
    mp_cfg.init_in_flight_chunks  = static_cast<uint32_t>(GetPrivateProfileIntA("mp_transfer", "mp_init_in_flight_chunks", congested_def ? 8 : 32, ini));
    mp_cfg.init_burst_chunks      = static_cast<uint32_t>(GetPrivateProfileIntA("mp_transfer", "mp_init_burst_chunks", congested_def ? 4 : 8, ini));
    mp_cfg.min_in_flight_chunks   = static_cast<uint32_t>(GetPrivateProfileIntA("mp_transfer", "mp_min_in_flight_chunks", congested_def ? 4 : 8, ini));
    mp_cfg.immediate_ack_refill   = GetPrivateProfileIntA("mp_transfer", "mp_immediate_ack_refill", 1, ini) != 0;
    mp_cfg.bbr_pacing             = GetPrivateProfileIntA("mp_transfer", "mp_bbr_pacing", 1, ini) != 0;
    mp_cfg.rtt_backoff_enable     = GetPrivateProfileIntA("mp_transfer", "mp_rtt_backoff_enable", 1, ini) != 0;
    mp_cfg.rtt_inflate_ratio_pct  = static_cast<uint32_t>(GetPrivateProfileIntA("mp_transfer", "mp_rtt_inflate_ratio_pct", 150, ini));
    mp_cfg.rtt_inflate_margin_ms  = static_cast<uint32_t>(GetPrivateProfileIntA("mp_transfer", "mp_rtt_inflate_margin_ms", 30, ini));
    mp_cfg.per_chunk_rto_enable   = GetPrivateProfileIntA("mp_transfer", "mp_per_chunk_rto_enable", 1, ini) != 0;
    mp_cfg.per_chunk_rto_min_sec  = ReadIniDouble("mp_transfer", "mp_per_chunk_rto_min_sec", 2.5, ini);
    mp_cfg.per_chunk_rto_max_sec  = ReadIniDouble("mp_transfer", "mp_per_chunk_rto_max_sec", 8.0, ini);
    mp_cfg.retransmit_timeout_sec = ReadIniDouble("mp_transfer", "mp_retransmit_timeout_sec", 10.0, ini);
    mp_cfg.zstd_payload           = GetPrivateProfileIntA("mp_transfer", "mp_zstd_payload", 0, ini) != 0;
    mp_cfg.zstd_level             = static_cast<int32_t>(GetPrivateProfileIntA("mp_transfer", "mp_zstd_level", 3, ini));
    mp_cfg.mp_activity_cb         = &hoi4_frame::NotifyMpTransferActive;
    const bool mp_ok = sub_disabled("mp")
        ? false
        : hoi4_mp::InitMpAccel(hoi4_base, mp_cfg);

    // ThreadPool Tamer (CTask::Wait + Init cap + WorkerEntry P/E pinning + P-WCH TryPop scout backoff)
    hoi4_tp::ThreadPoolConfig tp_cfg{};
    tp_cfg.task_wait_backoff   = GetPrivateProfileIntA("threadpool", "task_wait_backoff", 1, ini) != 0;
    tp_cfg.worker_scout_yield  = GetPrivateProfileIntA("threadpool", "worker_scout_yield", 1, ini) != 0;
    tp_cfg.worker_spin_hold_us = static_cast<uint32_t>(GetPrivateProfileIntA("threadpool", "worker_spin_hold_us", 0, ini));
    tp_cfg.normal_worker_cap   = static_cast<int32_t>(GetPrivateProfileIntA("threadpool", "normal_worker_cap", 0, ini));
    tp_cfg.low_worker_cap      = static_cast<int32_t>(GetPrivateProfileIntA("threadpool", "low_worker_cap", 0, ini));
    tp_cfg.pin_hybrid_cores      = pin_hybrid;
    tp_cfg.worker_wake_n_fix     = GetPrivateProfileIntA("threadpool", "worker_wake_n_fix", 1, ini) != 0;
    tp_cfg.worker_wake_storm_fix = GetPrivateProfileIntA("threadpool", "worker_wake_storm_fix", 1, ini) != 0;
    tp_cfg.worker_wake_cascade   = GetPrivateProfileIntA("threadpool", "worker_wake_cascade", 1, ini) != 0;
    const bool tp_ok = sub_disabled("threadpool")
        ? false
        : hoi4_tp::InitThreadPoolAccel(hoi4_base, tp_cfg, g_log_ch);

    // FrameGovernor v2 (MP-Aware Speed 1..5 cap + Lag-Behind Rescue + EntityAnim throttle + VSync unthrottle)
    hoi4_frame::FrameGovConfig fg_cfg{};
    fg_cfg.fg_speed5_decouple          = GetPrivateProfileIntA("frame_governor", "fg_speed5_decouple", 1, ini) != 0;
    fg_cfg.fg_speed5_render_ms         = static_cast<double>(GetPrivateProfileIntA("frame_governor", "fg_speed5_render_ms", 16, ini));
    fg_cfg.fg_idle_grace_ms            = static_cast<uint32_t>(GetPrivateProfileIntA("frame_governor", "fg_idle_grace_ms", 0, ini));
    fg_cfg.bg_render_interval_ms       = static_cast<double>(GetPrivateProfileIntA("frame_governor", "bg_render_interval_ms", 350, ini));
    fg_cfg.startup_skip_vsync          = GetPrivateProfileIntA("frame_governor", "startup_skip_vsync", 1, ini) != 0;
    fg_cfg.mp_all_speed_governor       = GetPrivateProfileIntA("frame_governor", "mp_all_speed_governor", 0, ini) != 0;
    fg_cfg.mp_target_render_ms         = static_cast<double>(GetPrivateProfileIntA("frame_governor", "mp_target_render_ms", 22, ini));
    fg_cfg.mp_interactive_render_ms    = static_cast<double>(GetPrivateProfileIntA("frame_governor", "mp_interactive_render_ms", 16, ini));
    fg_cfg.mp_input_hold_ms            = static_cast<uint32_t>(GetPrivateProfileIntA("frame_governor", "mp_input_hold_ms", 250, ini));
    fg_cfg.mp_lag_rescue_enable        = GetPrivateProfileIntA("frame_governor", "mp_lag_rescue_enable", 1, ini) != 0;
    fg_cfg.mp_lag_rescue_duty_pct      = static_cast<uint32_t>(GetPrivateProfileIntA("frame_governor", "mp_lag_rescue_duty_pct", 55, ini));
    fg_cfg.mp_lag_rescue_max_render_ms = static_cast<double>(GetPrivateProfileIntA("frame_governor", "mp_lag_rescue_max_render_ms", 66, ini));
    fg_cfg.entity_anim_interval_ms     = static_cast<double>(GetPrivateProfileIntA("frame_governor", "entity_anim_interval_ms", 0, ini));
    fg_cfg.mp_govern_when_paused       = GetPrivateProfileIntA("frame_governor", "mp_govern_when_paused", 0, ini) != 0;
    const bool fg_ok = sub_disabled("frame_gov", "frame_governor")
        ? false
        : hoi4_frame::InitFrameGovernor(hoi4_base, fg_cfg);
    hoi4_telemetry::InitTelemetry(g_log_dir, profile_a, avx2_active, hoi4_frame::NowMs());

    // Simulation & Render-Cull Hotspots (39 total hooks, 100% 0-RVA, 0-atomic hot paths)
    hoi4_sim::SimAccelConfig sim_cfg{};
    sim_cfg.modifier_getvalue_accel = GetPrivateProfileIntA("sim_accel", "modifier_getvalue_accel", 1, ini) != 0;
    sim_cfg.array_insert_memmove    = GetPrivateProfileIntA("sim_accel", "array_insert_memmove", 1, ini) != 0;
    sim_cfg.varmap_find_accel       = GetPrivateProfileIntA("sim_accel", "varmap_find_accel", 1, ini) != 0;
    sim_cfg.supply_heap_floyd_sift  = GetPrivateProfileIntA("sim_accel", "supply_heap_floyd_sift", 1, ini) != 0;
    sim_cfg.strategic_air_invert    = GetPrivateProfileIntA("sim_accel", "strategic_air_invert", 1, ini) != 0;
    sim_cfg.sparse_remove_o1        = GetPrivateProfileIntA("sim_accel", "sparse_remove_o1", 1, ini) != 0;
    sim_cfg.varmap_write_fastpath   = GetPrivateProfileIntA("sim_accel", "varmap_write_fastpath", 1, ini) != 0;
    sim_cfg.leaf_assert_bypass      = GetPrivateProfileIntA("sim_accel", "leaf_assert_bypass", 1, ini) != 0;
    sim_cfg.frustum_cull_simd       = GetPrivateProfileIntA("sim_accel", "frustum_cull_simd", 1, ini) != 0;
    sim_cfg.script_const_fastpath   = GetPrivateProfileIntA("sim_accel", "script_const_fastpath", 1, ini) != 0;
    sim_cfg.rel_can_trade_hoist     = GetPrivateProfileIntA("sim_accel", "rel_can_trade_hoist", 1, ini) != 0;
    sim_cfg.gauss_score_closedform  = GetPrivateProfileIntA("sim_accel", "gauss_score_closedform", 1, ini) != 0;
    sim_cfg.supply_helpers_accel    = GetPrivateProfileIntA("sim_accel", "supply_helpers_accel", 1, ini) != 0;
    sim_cfg.tree48_clear_iterative  = GetPrivateProfileIntA("sim_accel", "tree48_clear_iterative", 1, ini) != 0;
    sim_cfg.supply_motor_simd       = GetPrivateProfileIntA("sim_accel", "supply_motor_simd", 1, ini) != 0;
    sim_cfg.sound_fade_leaf         = GetPrivateProfileIntA("sim_accel", "sound_fade_leaf", 1, ini) != 0;
    sim_cfg.unit_supply_shadow_scan = GetPrivateProfileIntA("sim_accel", "unit_supply_shadow_scan", 1, ini) != 0;
    sim_cfg.varmap_clear_sso        = GetPrivateProfileIntA("sim_accel", "varmap_clear_sso", 1, ini) != 0;
    sim_cfg.fixed_sqrt_tls_memo     = GetPrivateProfileIntA("sim_accel", "fixed_sqrt_tls_memo", 1, ini) != 0;
    sim_cfg.supply_memo_fastpath    = GetPrivateProfileIntA("sim_accel", "supply_memo_fastpath", 1, ini) != 0;
    sim_cfg.arr4_resize_sse2        = GetPrivateProfileIntA("sim_accel", "arr4_resize_sse2", 1, ini) != 0;
    sim_cfg.missing_ref_copy_fix    = GetPrivateProfileIntA("sim_accel", "missing_ref_copy_fix", 1, ini) != 0;
    sim_cfg.heap8_sift_and_tag_eq   = GetPrivateProfileIntA("sim_accel", "heap8_sift_and_tag_eq", 1, ini) != 0;
    sim_cfg.supply_dijkstra_engine  = GetPrivateProfileIntA("sim_accel", "supply_dijkstra_engine", 1, ini) != 0;
    sim_cfg.naval_astar_engine      = GetPrivateProfileIntA("sim_accel", "naval_astar_engine", 1, ini) != 0;
    sim_cfg.main_spike_leaves       = GetPrivateProfileIntA("sim_accel", "main_spike_leaves", 1, ini) != 0;
    sim_cfg.state_astar_engine      = GetPrivateProfileIntA("sim_accel", "state_astar_engine", 1, ini) != 0;
    sim_cfg.overlord_stack_accel    = GetPrivateProfileIntA("sim_accel", "overlord_stack_accel", 1, ini) != 0;
    sim_cfg.supply_motor_bsearch    = GetPrivateProfileIntA("sim_accel", "supply_motor_bsearch", 1, ini) != 0;
    sim_cfg.airbase_fused_update    = GetPrivateProfileIntA("sim_accel", "airbase_fused_update", 1, ini) != 0;
    sim_cfg.state_trade_hash_sync   = GetPrivateProfileIntA("sim_accel", "state_trade_hash_sync", 1, ini) != 0;
    sim_cfg.sort16_fill16_simd      = GetPrivateProfileIntA("sim_accel", "sort16_fill16_simd", 1, ini) != 0;
    sim_cfg.wave11_final_sweep         = ReadIniBoolCompat("sim_accel", "airbase_state_supply_sweep", "wave11_final_sweep", true, ini);
    sim_cfg.hash_and_mp_accel          = GetPrivateProfileIntA("sim_accel", "hash_and_mp_accel", 1, ini) != 0;
    sim_cfg.formula_micro_jit          = GetPrivateProfileIntA("sim_accel", "formula_micro_jit", 1, ini) != 0;
    sim_cfg.bool_trigger_micro_jit     = GetPrivateProfileIntA("sim_accel", "bool_trigger_micro_jit", 1, ini) != 0;
    sim_cfg.parallel_render_sort       = GetPrivateProfileIntA("sim_accel", "parallel_render_sort", 1, ini) != 0;
    sim_cfg.wave14_deep_sweep          = ReadIniBoolCompat("sim_accel", "token_seqlock_and_hashed_str", "wave14_deep_sweep", true, ini);
    sim_cfg.peace_and_area_accel       = GetPrivateProfileIntA("sim_accel", "peace_and_area_accel", 1, ini) != 0;
    sim_cfg.wave16_17_spikes_workers   = ReadIniBoolCompat("sim_accel", "resource_leaves_and_workers", "wave16_17_spikes_workers", true, ini);
    sim_cfg.wave18_19_all_tiers        = ReadIniBoolCompat("sim_accel", "script_varmap_weather_frustum", "wave18_19_all_tiers", true, ini);
    sim_cfg.wave20_self_and_workers    = ReadIniBoolCompat("sim_accel", "trade_naval_rail_frontline", "wave20_self_and_workers", true, ini);
    sim_cfg.wave27_stutter_and_workers = ReadIniBoolCompat("sim_accel", "stutter_and_worker_opts", "wave27_stutter_and_workers", true, ini);
    sim_cfg.rvm_fast_opt               = ReadIniBoolCompat("sim_accel", "varmap_inline_fast", "wave_e3_rvm_fast", true, ini);
    sim_cfg.state_path_opt             = ReadIniBoolCompat("sim_accel", "state_path_opt", "wave_e3_state_path_opt", true, ini);
    sim_cfg.naval_path_opt             = ReadIniBoolCompat("sim_accel", "naval_path_opt", "wave_e3_naval_path_opt", true, ini);
    sim_cfg.state_trade_opt            = ReadIniBoolCompat("sim_accel", "state_trade_opt", "wave_e3_state_trade_opt", true, ini);
    sim_cfg.prod_arena_opt             = ReadIniBoolCompat("sim_accel", "prod_and_arena_opt", "wave_e3_prod_arena_opt", true, ini);
    sim_cfg.trade_bitmatrix_opt        = ReadIniBoolCompat("sim_accel", "trade_bitmatrix_opt", "wave_e4_trade_bitmatrix", true, ini);
    sim_cfg.tree48_empty_fast          = ReadIniBoolCompat("sim_accel", "tree48_empty_fast", "wave_e4_tree48_empty_fast", true, ini);
    sim_cfg.supply_lambdas_opt         = ReadIniBoolCompat("sim_accel", "supply_lambda_batch", "wave_e4_sup_lambdas", true, ini);
    sim_cfg.score_accum_opt            = ReadIniBoolCompat("sim_accel", "supply_score_accum_opt", "wave_e4_score_accum_opt", true, ini);
    sim_cfg.naval_memo_bfs_opt         = ReadIniBoolCompat("sim_accel", "naval_path_memo_opt", "wave_e4_naval_opt", true, ini);
    sim_cfg.map_dist_d2_lut            = ReadIniBoolCompat("sim_accel", "map_distance_lut_opt", "wave_e4_d2_lut", true, ini);
    sim_cfg.scriptval_micro_opt        = ReadIniBoolCompat("sim_accel", "scriptval_micro_opts", "wave_e4_scriptval_opt", true, ini);
    sim_cfg.can_produce_opt            = ReadIniBoolCompat("sim_accel", "can_produce_inline_opt", "wave_e4_can_produce_opt", true, ini);
    sim_cfg.mod_add_batch_opt          = ReadIniBoolCompat("sim_accel", "mod_add_batch_opt", "wave_e5_mod_add_batch", true, ini);
    sim_cfg.crt_memcmp_sse2            = ReadIniBoolCompat("sim_accel", "crt_memcmp_sse2_opt", "wave_e5_crt_memcmp", true, ini);
    sim_cfg.sim_leaf_inlines           = ReadIniBoolCompat("sim_accel", "sim_leaf_fastpaths", "wave_e5_sim_leaves", true, ini);
    sim_cfg.air_hotspot_opt            = ReadIniBoolCompat("sim_accel", "air_score_and_wings_opt", "wave_e5_air_hotspots", true, ini);
    sim_cfg.lpt_static_shadow_steal = GetPrivateProfileIntA("threadpool", "lpt_static_shadow_steal", 1, ini) != 0;
    sim_cfg.enable_late_accel       = !sub_disabled("late_accel");
    sim_cfg.enable_lpt_sched        = !sub_disabled("lpt_sched", "threadpool");
    sim_cfg.enable_collapse_accel   = !sub_disabled("collapse");
    sim_cfg.enable_supply_pwch      = !sub_disabled("supply", "supply_pwch");
    sim_cfg.enable_kswi_jit         = !sub_disabled("kswi_jit", "script_accel");
    sim_cfg.enable_jzmc_accel       = !sub_disabled("jzmc", "script_accel");
    sim_cfg.enable_unit_ai_accel    = !sub_disabled("unit_ai");
    sim_cfg.enable_render_accel     = !sub_disabled("render");
    if (sub_disabled("supply")) {
        sim_cfg.supply_heap_floyd_sift  = false;
        sim_cfg.supply_helpers_accel    = false;
        sim_cfg.supply_motor_simd       = false;
        sim_cfg.unit_supply_shadow_scan = false;
        sim_cfg.supply_memo_fastpath    = false;
        sim_cfg.supply_dijkstra_engine  = false;
        sim_cfg.supply_motor_bsearch    = false;
        sim_cfg.supply_lambdas_opt      = false;
        sim_cfg.score_accum_opt         = false;
    }
    if (sub_disabled("script_accel")) {
        sim_cfg.script_const_fastpath  = false;
        sim_cfg.varmap_find_accel      = false;
        sim_cfg.varmap_write_fastpath  = false;
        sim_cfg.varmap_clear_sso       = false;
        sim_cfg.formula_micro_jit      = false;
        sim_cfg.bool_trigger_micro_jit = false;
        sim_cfg.rvm_fast_opt           = false;
        sim_cfg.scriptval_micro_opt    = false;
    }
    if (sub_disabled("render")) {
        sim_cfg.frustum_cull_simd    = false;
        sim_cfg.parallel_render_sort = false;
    }
    sim_cfg.mp_activity_cb          = &hoi4_frame::NotifyMpTransferActive;
    sim_cfg.is_ecore_fn             = &hoi4_tp::IsCurrentThreadECoreWorker;
    sim_cfg.get_pool_split_fn       = &hoi4_tp::GetWorkerPoolSplit;
    const bool sim_ok = sub_disabled("sim_cache", "sim_accel")
        ? false
        : hoi4_sim::InitSimAccel(hoi4_base, sim_cfg);

    // SIMD zlib-ng v2.2.4 drop-in bridge over HOI4 legacy scalar zlib 1.2.8 (3-6x save/load/MP!)
    uint32_t zng_hooks = 0u;
    if (!sub_disabled("zlib", "compression") &&
        GetPrivateProfileIntA("compression", "zlib_ng_bridge", 1, ini) != 0) {
        ckit::zng::ZlibTargetAddresses za{};
        if (s.rva_zlib_deflate_init2) za.deflate_init2 = hoi4_base + s.rva_zlib_deflate_init2;
        if (s.rva_zlib_deflate)       za.deflate       = hoi4_base + s.rva_zlib_deflate;
        if (s.rva_zlib_deflate_end)   za.deflate_end   = hoi4_base + s.rva_zlib_deflate_end;
        if (s.rva_zlib_deflate_reset) za.deflate_reset = hoi4_base + s.rva_zlib_deflate_reset;
        if (s.rva_zlib_inflate_init2) za.inflate_init2 = hoi4_base + s.rva_zlib_inflate_init2;
        if (s.rva_zlib_inflate_init)  za.inflate_init  = hoi4_base + s.rva_zlib_inflate_init;
        if (s.rva_zlib_inflate)       za.inflate       = hoi4_base + s.rva_zlib_inflate;
        if (s.rva_zlib_inflate_end)   za.inflate_end   = hoi4_base + s.rva_zlib_inflate_end;
        if (s.rva_zlib_inflate_reset) za.inflate_reset = hoi4_base + s.rva_zlib_inflate_reset;
        if (s.rva_zlib_crc32_little)  za.crc32         = hoi4_base + s.rva_zlib_crc32_little;
        if (s.rva_zlib_adler32)       za.adler32       = hoi4_base + s.rva_zlib_adler32;
        ckit::zng::ZlibBridgeConfig zcfg{};
        zcfg.deflate_level_cap     = static_cast<int32_t>(GetPrivateProfileIntA("compression", "deflate_level_cap", 0, ini));
        zcfg.require_inflate_reset = true;
        zng_hooks = ckit::zng::InstallZlibNgBridgeHooks(za, zcfg);
    }

    hoi4_bench::BenchConfig b_cfg{};
    b_cfg.log_bench       = GetPrivateProfileIntA("general", "log_bench", 1, ini) != 0;
    b_cfg.auto_exit_hours = static_cast<uint32_t>(GetPrivateProfileIntA("general", "auto_exit_hours", 0, ini));
    b_cfg.dll_dir         = g_log_dir;
    b_cfg.on_first_tick   = &ReclaimStartupVfsOnFirstTick;
    const bool bench_ok = sub_disabled("bench")
        ? false
        : hoi4_bench::InitHourlyBench(hoi4_base, b_cfg, hoi4_frame::NowMs());

    eng::patch::EndHookBatch();
    eng::patch::SealNearPool();

    const auto hst = eng::patch::GetHookStats();
    const auto sst = hoi4_startup::GetStartupAccelStats();
    const auto mst = hoi4_mp::GetMpAccelStats();
    _snprintf_s(msg, sizeof(msg), _TRUNCATE,
                "[READY] %s v%s active: mimalloc=%d vfs=%d seq=%d ff=%d startup=%d(shd=%d shd_lk=%d tex=%d pfs=%d pref=%d/%d) save_spool=%d mp_accel=%d(hooks=%u win=%u) zng=%u tp=%d frame_gov=%d sim=%d bench=%d | struct_off=%u/%u | hooks(near5=%zu abs14=%zu patch=%zu wx_sealed=%d)",
                HOI4_PERF_PRODUCT_NAME, HOI4_PERF_VERSION_STR,
                slab_ok ? 1 : 0, vfs_ok ? 1 : 0, seq_ok ? 1 : 0, ff_ok ? 1 : 0, startup_ok ? 1 : 0,
                sst.shader_cache_active ? 1 : 0, sst.shader_lookup_hooked ? 1 : 0, sst.tex_neg_hooked ? 1 : 0,
                sst.physfs_buf_hooked ? 1 : 0,
                sst.prefetch_armed ? 1 : 0, sst.prefetch_learning ? 1 : 0,
                save_ok ? 1 : 0,
                mp_ok ? 1 : 0, mst.hooks_installed, mst.configured_max_window,
                zng_hooks,
                tp_ok ? 1 : 0, fg_ok ? 1 : 0, sim_ok ? 1 : 0, bench_ok ? 1 : 0,
                s.struct_offsets_resolved, 6u,
                hst.inline_near5_hooks, hst.inline_abs14_hooks, hst.code_bytes_patches, hst.pool_is_wx_sealed ? 1 : 0);
    LogLine(msg);
    const auto t2st = hoi4_tier2::GetTier2Stats();
    if (tier2_ok || t2st.active) {
        _snprintf_s(msg, sizeof(msg), _TRUNCATE,
                    "[TIER2] BREAKING OPTIONS ACTIVE | hash=#%s | checksum_guard=%d vfs=%d | ai_sleep=%d(div=%u wake=%ud off_major=0x%X gs_ai=0x%X/0x%X) | ai_strat=%u | defines_preset=%u | supply_interval=%uh",
                    t2st.config_hash_hex,
                    t2st.checksum_guard_active ? 1 : 0,
                    t2st.vfs_overlay_active ? 1 : 0,
                    t2st.ai_sleep_active ? 1 : 0,
                    t2st.ai_sleep_divisor,
                    t2_cfg.Normalized().ai_sleep_wake_days,
                    s.off_country_is_major,
                    s.off_gs_ai_flag_a,
                    s.off_gs_ai_flag_b,
                    t2st.ai_strategy_sleep,
                    t2st.defines_preset,
                    t2st.supply_interval_hours);
        LogLine(msg);
    }
    eng::log::FlushAll();
}

void ShutdownPlugin(bool process_terminating) {
    if (!g_initialized) return;
    if (process_terminating) {
        eng::log::NotifyProcessTerminating();
    }
    hoi4_save::ShutdownSaveAccel(process_terminating);
    hoi4_tier2::ShutdownTier2();
    hoi4_mp::ShutdownMpAccel();
    hoi4_telemetry::FlushPendingWindow(hoi4_frame::NowMs());
    hoi4_bench::WriteSummaryReport(g_log_dir, g_pe_summary);
    eng::log::FlushAll();
    hoi4_startup::ShutdownStartupAccel(process_terminating);
    if (!process_terminating) {
        ckit::vfs::DetachStartupFileAttrCacheIat();
        ckit::vfs::DetachStartupSeqReadHintIat();
        ckit::vfs::DetachStartupFindFirstAccelIat();
        delete g_startup_vfs_cache;
        g_startup_vfs_cache = nullptr;
        ckit::jit::ShutdownJit(false);
        hoi4_accel::ShutdownKswiJit(false);
        eng::patch::UninstallAllHooks();
        eng::slab::ShutdownSlabAllocator();
    }
    eng::compat::ShutdownCompatShield(process_terminating);
    eng::log::ShutdownAsyncLogger(process_terminating);
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        InitPlugin(hinstDLL);
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        ShutdownPlugin(lpvReserved != nullptr);
    }
    return TRUE;
}
