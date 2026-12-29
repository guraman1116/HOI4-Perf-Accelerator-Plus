#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "hoi4_save_accel.h"
#include "async_log.h"
#include "hook_util.h"
#include "x64_len_dec.h"

#include <cstring>
#include <string>

namespace hoi4_save {

namespace {

ckit::save::PhysfsAsyncSaveSpool g_spool{8u};

bool WideToUtf8(const wchar_t* src, std::string& out) {
    out.clear();
    if (!src || !src[0]) return false;
    const int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return false;
    out.resize(static_cast<size_t>(n - 1));
    return WideCharToMultiByte(CP_UTF8, 0, src, -1, out.data(), n, nullptr, nullptr) == n;
}

void* ResolveHostExportByNameOrPrefix(uintptr_t host_base,
                                      const char* plain,
                                      const char* mangled_prefix) noexcept {
    if (!host_base) return nullptr;
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(host_base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return nullptr;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
            host_base + static_cast<size_t>(dos->e_lfanew));
        if (nt->Signature != IMAGE_NT_SIGNATURE ||
            nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
            return nullptr;
        }
        const uint32_t img_sz = nt->OptionalHeader.SizeOfImage;
        const auto& dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        if (!dd.VirtualAddress || dd.Size < sizeof(IMAGE_EXPORT_DIRECTORY) ||
            dd.VirtualAddress >= img_sz) {
            return nullptr;
        }
        const auto* exp   = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(host_base + dd.VirtualAddress);
        const auto* names = reinterpret_cast<const uint32_t*>(host_base + exp->AddressOfNames);
        const auto* ords  = reinterpret_cast<const uint16_t*>(host_base + exp->AddressOfNameOrdinals);
        const auto* funcs = reinterpret_cast<const uint32_t*>(host_base + exp->AddressOfFunctions);
        const size_t mlen = mangled_prefix ? std::strlen(mangled_prefix) : 0u;
        void* found = nullptr;
        uint32_t matches = 0u;
        for (uint32_t i = 0u; i < exp->NumberOfNames; ++i) {
            const uint32_t nrva = names[i];
            if (!nrva || nrva >= img_sz) continue;
            const char* sym = reinterpret_cast<const char*>(host_base + nrva);
            const bool eq = (plain && std::strcmp(sym, plain) == 0) ||
                            (mangled_prefix && std::strncmp(sym, mangled_prefix, mlen) == 0);
            if (!eq) continue;
            ++matches;
            if (matches > 1u) return nullptr;
            const uint16_t ord = ords[i];
            if (ord >= exp->NumberOfFunctions) return nullptr;
            const uint32_t frva = funcs[ord];
            if (!frva || frva >= img_sz) return nullptr;
            found = reinterpret_cast<void*>(host_base + frva);
        }
        return (matches == 1u) ? found : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

}

bool IsLocalHoi4SavePath(const char* fname) noexcept {
    return ckit::save::IsLocalSavePath<512, false>(fname, ".hoi4", ".tmp");
}

bool IsSpoolHandle(const void* file) noexcept {
    return g_spool.IsSpoolHandle(file);
}

bool InitSaveAccel(uintptr_t host_base, const SaveAccelConfig& cfg) {
    if (!cfg.async_save_spool || !host_base) return false;

#ifndef CKIT_SAVE_COMMIT_RESULTS_VERSION
    if (cfg.log_channel != eng::log::kInvalidChannel)
        eng::log::AppendLine(cfg.log_channel, "[SAVE] Native saves retained: SDK lacks async commit error handling.");
    return false;
#else
    return g_spool.InstallHooks(host_base, ckit::save::LocalSpoolConfig(
        cfg, &IsLocalHoi4SavePath, 512u * 1024u * 1024u, false));
#endif
}

bool FlushSaveSpoolBarrier() noexcept {
    return g_spool.FlushBarrierTimeout(UINT32_MAX);
}

void ShutdownSaveAccel(bool process_terminating) noexcept {
    g_spool.Shutdown(process_terminating);
}

SaveAccelStats GetSaveAccelStats() noexcept {
    const auto st = g_spool.Stats();
    SaveAccelStats out{};
    out.active              = st.active;
    out.hooks_installed     = st.hooks_installed;
    out.commits_submitted   = st.commits_submitted;
    out.commits_completed   = st.commits_completed;
    out.commits_failed      = st.commits_failed;
#ifdef CKIT_SAVE_COMMIT_RESULTS_VERSION
    out.last_failure_id     = st.last_failure_id;
    out.last_error          = st.last_error;
    out.unresolved_paths    = st.unresolved_paths;
#endif
    out.barrier_flushes     = st.barrier_flushes;
    out.last_raw_bytes      = st.last_raw_bytes;
    out.last_handoff_us     = st.last_handoff_us;
    out.last_disk_commit_us = st.last_disk_commit_us;
    return out;
}

bool VerifySaveQuitBarrierTargetsOffline(uintptr_t host_base,
                                         uint32_t& out_deinit_rva,
                                         uint32_t& out_exit_iat_rva) noexcept {
    out_deinit_rva   = 0u;
    out_exit_iat_rva = 0u;
    if (!host_base) return false;
    void* p_deinit = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_deinit", "?PHYSFS_deinit@@");
    if (!p_deinit) return false;
    const uintptr_t deinit_addr = reinterpret_cast<uintptr_t>(p_deinit);
    if (deinit_addr <= host_base) return false;
    const size_t near_len = sig_x64::AutoComputeNearLen(reinterpret_cast<const uint8_t*>(deinit_addr), 32u);
    if (near_len < 5u) return false;

    const uintptr_t exit_slot = eng::patch::ResolveIatSlotSafe(host_base, "kernel32.dll", "ExitProcess");
    if (exit_slot <= host_base) return false;

    out_deinit_rva   = static_cast<uint32_t>(deinit_addr - host_base);
    out_exit_iat_rva = static_cast<uint32_t>(exit_slot - host_base);
    return true;
}

bool RunSaveSpoolBarrierUnitTest() {
    wchar_t tmp_dir[MAX_PATH]{};
    const DWORD dlen = GetTempPathW(MAX_PATH, tmp_dir);
    if (dlen == 0u || dlen >= MAX_PATH - 64u) return false;

    std::string tmp_dir_utf8;
    if (!WideToUtf8(tmp_dir, tmp_dir_utf8)) return false;

    const std::string rel_name =
        "hoi4_save_barrier_test_" + std::to_string(GetCurrentProcessId()) + ".hoi4";
    std::wstring target_path;
    if (!ckit::save::PhysfsAsyncSaveSpool::NormalizeUtf8SavePathW(
            tmp_dir_utf8.c_str(), rel_name.c_str(), target_path)) {
        return false;
    }
    DeleteFileW(target_path.c_str());

    static constexpr char kExpected[] = "HOI4txt\n# async_save_spool quit barrier integrity payload\n";
    constexpr size_t kExpectedLen = sizeof(kExpected) - 1u;

    const auto st0 = g_spool.Stats();
    const auto stats_before = GetSaveAccelStats();
    void* h = g_spool.OpenSpoolHandle(tmp_dir_utf8.c_str(), rel_name.c_str());
    if (!h || !IsSpoolHandle(h)) return false;

    const bool io_ok =
        (g_spool.WriteBytes(h, kExpected, kExpectedLen) == static_cast<int64_t>(kExpectedLen)) &&
        (g_spool.TellHandle(h) == static_cast<int64_t>(kExpectedLen)) &&
        (g_spool.FileLengthHandle(h) == static_cast<int64_t>(kExpectedLen)) &&
        (g_spool.FlushHandle(h) == 1);
    const bool closed_ok = (g_spool.CloseSpoolHandle(h) == 1) && !IsSpoolHandle(h);
    if (!io_ok || !closed_ok) {
        FlushSaveSpoolBarrier();
        DeleteFileW(target_path.c_str());
        return false;
    }

    const auto st_mid = g_spool.Stats();
    const bool accounting_ok =
        (st_mid.pending_commits >= 1u && st_mid.pending_commits < 0x80000000u) ||
        (st_mid.commits_completed >= st0.commits_completed + 1u);

    const bool saved = FlushSaveSpoolBarrier();

    const auto st_end = g_spool.Stats();
    const bool pending_zero = !g_spool.HasPendingCommits() && (st_end.pending_commits == 0u);
    const auto stats_after  = GetSaveAccelStats();

    bool file_ok = false;
    HANDLE hf = CreateFileW(target_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf != INVALID_HANDLE_VALUE) {
        char buf[128]{};
        DWORD nread = 0u;
        if (ReadFile(hf, buf, sizeof(buf), &nread, nullptr) &&
            nread == static_cast<DWORD>(kExpectedLen) &&
            std::memcmp(buf, kExpected, kExpectedLen) == 0) {
            file_ok = true;
        }
        CloseHandle(hf);
    }
#ifdef CKIT_SAVE_COMMIT_RESULTS_VERSION
    bool recovered = false;
    HANDLE lock = CreateFileW(target_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (lock != INVALID_HANDLE_VALUE) {
        const auto submit = [&] {
            void* file = g_spool.OpenSpoolHandle(tmp_dir_utf8.c_str(), rel_name.c_str());
            return file && g_spool.WriteBytes(file, kExpected, kExpectedLen) == static_cast<int64_t>(kExpectedLen) &&
                   g_spool.CloseSpoolHandle(file) == 1;
        };
        const bool rejected = submit() && !FlushSaveSpoolBarrier() && !g_spool.HasPendingCommits();
        const auto failed = GetSaveAccelStats();
        const auto recovery = g_spool.LastFailure();
        CloseHandle(lock);
        if (rejected && recovery.sequence == failed.last_failure_id && !recovery.recovery_path.empty())
            DeleteFileW(recovery.recovery_path.c_str());
        recovered = rejected && failed.unresolved_paths == 1u && failed.last_error && failed.last_failure_id &&
                    submit() && FlushSaveSpoolBarrier() && GetSaveAccelStats().unresolved_paths == 0u;
    }
#else
    constexpr bool recovered = true;
#endif
    DeleteFileW(target_path.c_str());

    return saved && recovered && accounting_ok &&
           pending_zero &&
           st_end.sync_fallbacks == st0.sync_fallbacks &&
           stats_after.commits_submitted >= stats_before.commits_submitted + 1u &&
           stats_after.commits_completed >= stats_before.commits_completed + 1u &&
           stats_after.commits_failed == stats_before.commits_failed &&
           file_ok;
}

}
