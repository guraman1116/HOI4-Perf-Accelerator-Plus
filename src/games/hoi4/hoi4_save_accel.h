#pragma once
#include <cstdint>
#include "physfs_async_save_spool.h"

namespace hoi4_save {

struct SaveAccelConfig {
    bool   async_save_spool          = true;    // Background atomic disk commit for local .hoi4 saves via AsyncCommitSpool
    bool   enable_tier2_vfs          = false;   // Also install PhysFS read-overlay hooks for Tier 2 virtual defines & checksum guard
    bool   skip_set_buffer_hook      = false;   // Skip PHYSFS_setBuffer hook when StartupAccel adaptive buffer hook already guards handles
    bool (*is_mp_active_fn)() noexcept = nullptr; // Optional MP transfer active probe (bypasses async spool during Hotjoin)
    uint32_t log_channel             = 0xFFFFFFFFu;
    bool   confirm_all_writes        = false;
};

struct SaveAccelStats {
    bool     active              = false;
    uint32_t hooks_installed     = 0u;
    uint64_t commits_submitted   = 0u;
    uint64_t commits_completed   = 0u;
    uint64_t commits_failed      = 0u;
    uint64_t barrier_flushes     = 0u;
    uint64_t last_raw_bytes      = 0u;
    uint64_t last_handoff_us     = 0u;
    uint64_t last_disk_commit_us = 0u;
    uint64_t last_failure_id     = 0u;
    uint32_t last_error          = 0u;
    uint32_t unresolved_paths    = 0u;
};

bool IsLocalHoi4SavePath(const char* fname) noexcept;

bool IsSpoolHandle(const void* file) noexcept;

bool InitSaveAccel(uintptr_t host_base, const SaveAccelConfig& cfg);

bool FlushSaveSpoolBarrier() noexcept;

void ShutdownSaveAccel(bool process_terminating) noexcept;

SaveAccelStats GetSaveAccelStats() noexcept;

bool VerifySaveQuitBarrierTargetsOffline(uintptr_t host_base,
                                         uint32_t& out_deinit_rva,
                                         uint32_t& out_exit_iat_rva) noexcept;

bool RunSaveSpoolBarrierUnitTest();

}
