#pragma once
#include <cstdint>
#include "physfs_async_save_spool.h"

namespace hoi4_save {

using SaveAccelConfig = ckit::save::LocalSaveOptions;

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
