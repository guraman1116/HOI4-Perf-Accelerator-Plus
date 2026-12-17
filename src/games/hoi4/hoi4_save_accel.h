#pragma once
#include <cstdint>

namespace hoi4_save {

struct SaveAccelConfig {
    bool   async_save_spool            = true;
    bool   skip_set_buffer_hook        = false;
    bool (*is_mp_active_fn)() noexcept = nullptr;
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
};

// Matches safe relative save paths under "save games/" ending in ".hoi4" or ".tmp".
bool IsLocalHoi4SavePath(const char* fname) noexcept;

bool IsSpoolHandle(const void* file) noexcept;

// Call inside BeginHookBatch()..EndHookBatch() (safe under DllMain Loader Lock; spawns zero threads).
bool InitSaveAccel(uintptr_t host_base, const SaveAccelConfig& cfg);

void FlushSaveSpoolBarrier() noexcept;

void ShutdownSaveAccel(bool process_terminating) noexcept;

SaveAccelStats GetSaveAccelStats() noexcept;

bool VerifySaveQuitBarrierTargetsOffline(uintptr_t host_base,
                                         uint32_t& out_deinit_rva,
                                         uint32_t& out_exit_iat_rva) noexcept;

bool RunSaveSpoolBarrierUnitTest();

} // namespace hoi4_save
