#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "hoi4_save_accel.h"
#include "hoi4_tier2.h"
#include "async_log.h"
#include "physfs_async_save_spool.h"
#include "physfs_vfs_cache.h"
#include "hook_util.h"
#include "x64_len_dec.h"

#include <atomic>
#include <cstring>
#include <string>
#include <utility>

namespace hoi4_save {

namespace {

using FnPhysfsOpenWrite   = void*(__fastcall*)(const char* fname);
using FnPhysfsWriteBytes  = int64_t(__fastcall*)(void* file, const void* buf, uint64_t len);
using FnPhysfsWrite       = int64_t(__fastcall*)(void* file, const void* buf, uint32_t obj_sz, uint32_t obj_cnt);
using FnPhysfsFlush       = int(__fastcall*)(void* file);
using FnPhysfsSetBuffer   = int(__fastcall*)(void* file, uint64_t bufsize);
using FnPhysfsTell        = int64_t(__fastcall*)(void* file);
using FnPhysfsSeek        = int(__fastcall*)(void* file, uint64_t pos);
using FnPhysfsFileLength  = int64_t(__fastcall*)(void* file);
using FnPhysfsClose       = int(__fastcall*)(void* file);
using FnPhysfsGetWriteDir = const char*(__fastcall*)();
using FnPhysfsDoOpenWrite = void*(__fastcall*)(const char* fname, int appending);
using FnPhysfsOpenRead    = void*(__fastcall*)(const char* fname);
using FnPhysfsReadBytes   = int64_t(__fastcall*)(void* file, void* buf, uint64_t len);
using FnPhysfsRead        = int64_t(__fastcall*)(void* file, void* buf, uint32_t obj_sz, uint32_t obj_cnt);
using FnPhysfsEof         = int(__fastcall*)(void* file);
using FnPhysfsOpenAppend  = void*(__fastcall*)(const char* fname);
using FnPhysfsDelete      = int(__fastcall*)(const char* fname);
using FnPhysfsStat        = int(__fastcall*)(const char* fname, void* st);
using FnPhysfsExists      = int(__fastcall*)(const char* fname);
using FnPhysfsGetRealDir  = const char*(__fastcall*)(const char* fname);
using FnPhysfsFindDir     = void*(__fastcall*)(const char* fname);
using FnPhysfsEnumerate   = int(__fastcall*)(const char* dir, void* cb, void* data);
using FnPhysfsEnumFiles   = char**(__fastcall*)(const char* dir);
using FnPhysfsFreeList    = void(__fastcall*)(void* list_var);
// Clausewitz HOI4 custom 5-arg PHYSFS_enumerate callback ABI:
// PHYSFS_EnumerateCallbackResult (*)(void* data, const char* origdir, const char* fname,
//                                    PHYSFS_FileType type, std::string&& real_path)
using FnPhysfsEnumCb      = int(__fastcall*)(void* data, const char* origdir, const char* fname,
                                             int file_type, std::string&& real_path);
static_assert(sizeof(std::string) == 32u, "MSVC x64 Release std::string ABI required for PHYSFS_enumerate callback");
using FnPhysfsDeinit      = int(__fastcall*)();
using FnMoveFileExW       = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, DWORD);
using FnDeleteFileW       = BOOL(WINAPI*)(LPCWSTR);
using FnExitProcess       = void(WINAPI*)(UINT);

ckit::save::PhysfsAsyncSaveSpool g_spool{8u};

// Unified PhysFS hook state (used only when Tier 2 virtual VFS overlay is enabled,
// so Tier 2 read-overlay and async save spool share a single set of PhysFS export hooks).
std::atomic<bool>     g_unified_mode{false};
std::atomic<bool>     g_unified_spool_active{false};
std::atomic<bool>     g_tier2_vfs_ready{false};
std::atomic<bool>     g_unified_vfs_barrier_registered{false};
std::atomic<uint32_t> g_unified_hooks_installed{0u};
bool                (*g_is_mp_active_fn)() noexcept = nullptr;

FnPhysfsOpenWrite   g_orig_open_write    = nullptr;
FnPhysfsDoOpenWrite g_orig_do_open_write = nullptr;
FnPhysfsWriteBytes  g_orig_write_bytes   = nullptr;
FnPhysfsWrite       g_orig_write         = nullptr;
FnPhysfsFlush       g_orig_flush         = nullptr;
FnPhysfsSetBuffer   g_orig_set_buffer    = nullptr;
FnPhysfsTell        g_orig_tell          = nullptr;
FnPhysfsSeek        g_orig_seek          = nullptr;
FnPhysfsFileLength  g_orig_file_length   = nullptr;
FnPhysfsClose       g_orig_close         = nullptr;
FnPhysfsGetWriteDir g_get_write_dir      = nullptr;
FnPhysfsOpenRead    g_orig_open_read     = nullptr;
FnPhysfsReadBytes   g_orig_read_bytes    = nullptr;
FnPhysfsRead        g_orig_read          = nullptr;
FnPhysfsEof         g_orig_eof           = nullptr;
FnPhysfsOpenAppend  g_orig_open_append   = nullptr;
FnPhysfsDelete      g_orig_delete        = nullptr;
FnPhysfsStat        g_orig_stat          = nullptr;
FnPhysfsExists      g_orig_exists        = nullptr;
FnPhysfsGetRealDir  g_orig_get_real_dir  = nullptr;
FnPhysfsFindDir     g_orig_find_dir      = nullptr;
FnPhysfsEnumerate   g_orig_enumerate     = nullptr;
FnPhysfsEnumFiles   g_orig_enum_files    = nullptr;
FnPhysfsFreeList    g_orig_free_list     = nullptr;
FnPhysfsDeinit      g_orig_deinit        = nullptr;
thread_local bool   t_tier2_enum_injected = false;
std::atomic<FnMoveFileExW> g_orig_move_file_ex_w{nullptr};
std::atomic<FnDeleteFileW> g_orig_delete_file_w{nullptr};
std::atomic<FnExitProcess> g_orig_exit_process{nullptr};

inline char ToLowerAscii(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
}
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

bool InstallExportHook(const char* name, void* target, void* detour, void** out_orig) {
    if (!target || !detour || !out_orig) return false;
    const uintptr_t addr = reinterpret_cast<uintptr_t>(target);
    const auto* code = reinterpret_cast<const uint8_t*>(addr);
    const size_t near_len = sig_x64::AutoComputeNearLen(code, 32u);
    const size_t abs_len  = sig_x64::AutoComputeNearLen(code, 32u, 14u);
    if (near_len < 5u) return false;
    return eng::patch::InstallInlineAuto(
        name, addr, near_len, abs_len ? abs_len : 14u, detour, out_orig) && (*out_orig != nullptr);
}

void* DecodeTailJmpDoOpenWrite(void* open_write_fn) noexcept {
    if (!open_write_fn) return nullptr;
    __try {
        const auto* c = reinterpret_cast<const uint8_t*>(open_write_fn);
        // `33 D2 E9 <rel32>` (xor edx, edx; jmp doOpenWrite)
        if (c[0] == 0x33u && c[1] == 0xD2u && c[2] == 0xE9u) {
            int32_t rel = 0;
            std::memcpy(&rel, c + 3, 4u);
            return const_cast<uint8_t*>(c + 7 + rel);
        }
        return nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void* DecodeSubRsp28CallHelper(void* fn) noexcept {
    if (!fn) return nullptr;
    __try {
        const auto* c = reinterpret_cast<const uint8_t*>(fn);
        if (c[0] == 0x48u && c[1] == 0x83u && c[2] == 0xECu && c[3] == 0x28u && c[4] == 0xE8u) {
            int32_t rel = 0;
            std::memcpy(&rel, c + 5, 4u);
            return const_cast<uint8_t*>(c + 9 + rel);
        }
        return nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void* TryOpenUnifiedSpool(const char* fname) {
    const bool mp_active = g_is_mp_active_fn ? g_is_mp_active_fn() : false;
    if (g_unified_spool_active.load(std::memory_order_acquire) &&
        fname && g_get_write_dir && !mp_active && IsLocalHoi4SavePath(fname)) {
        const char* wdir = g_get_write_dir();
        if (wdir && wdir[0]) {
            return g_spool.OpenSpoolHandle(wdir, fname);
        }
    }
    return nullptr;
}

void MaybeUnifiedBarrierAscii(const char* fname) noexcept {
    if (g_spool.HasPendingCommits() &&
        ckit::save::PhysfsAsyncSaveSpool::ContainsSaveGamesAscii(fname)) {
        FlushSaveSpoolBarrier();
    }
}

void MaybeUnifiedBarrierWide(LPCWSTR wpath) noexcept {
    if (g_spool.HasPendingCommits() &&
        ckit::save::PhysfsAsyncSaveSpool::ContainsSaveGamesWide(wpath)) {
        FlushSaveSpoolBarrier();
    }
}

void* __fastcall DetourPhysfsOpenWrite(const char* fname) {
    if (void* h = TryOpenUnifiedSpool(fname)) {
        return h;
    }
    MaybeUnifiedBarrierAscii(fname);
    return g_orig_open_write(fname);
}

// HOI4 compiles PHYSFS_openWrite as `xor edx, edx; jmp doOpenWrite` and PHYSFS_openAppend as `mov edx, 1; jmp doOpenWrite`.
void* __fastcall DetourPhysfsDoOpenWrite(const char* fname, int appending) {
    if (appending == 0) {
        if (void* h = TryOpenUnifiedSpool(fname)) {
            return h;
        }
    }
    MaybeUnifiedBarrierAscii(fname);
    return g_orig_do_open_write(fname, appending);
}

int64_t __fastcall DetourPhysfsWriteBytes(void* file, const void* buf, uint64_t len) {
    if (g_spool.IsSpoolHandle(file)) {
        return g_spool.WriteBytes(file, buf, len);
    }
    return g_orig_write_bytes(file, buf, len);
}

int64_t __fastcall DetourPhysfsWrite(void* file, const void* buf, uint32_t obj_sz, uint32_t obj_cnt) {
    if (g_spool.IsSpoolHandle(file)) {
        return g_spool.WriteObjects(file, buf, obj_sz, obj_cnt);
    }
    return g_orig_write(file, buf, obj_sz, obj_cnt);
}

int __fastcall DetourPhysfsFlush(void* file) {
    if (hoi4_tier2::IsVirtualReadHandle(file)) return 1;
    if (g_spool.IsSpoolHandle(file)) return g_spool.FlushHandle(file);
    return g_orig_flush(file);
}

int __fastcall DetourPhysfsSetBuffer(void* file, uint64_t bufsize) {
    if (hoi4_tier2::IsVirtualReadHandle(file)) return 1;
    if (g_spool.IsSpoolHandle(file)) return g_spool.SetBufferHandle(file, bufsize);
    return g_orig_set_buffer ? g_orig_set_buffer(file, bufsize) : 0;
}

int64_t __fastcall DetourPhysfsTell(void* file) {
    if (hoi4_tier2::IsVirtualReadHandle(file)) {
        return hoi4_tier2::VfsTell(file);
    }
    if (g_spool.IsSpoolHandle(file)) {
        return g_spool.TellHandle(file);
    }
    return g_orig_tell(file);
}

int __fastcall DetourPhysfsSeek(void* file, uint64_t pos) {
    if (hoi4_tier2::IsVirtualReadHandle(file)) {
        return hoi4_tier2::VfsSeek(file, pos);
    }
    if (g_spool.IsSpoolHandle(file)) {
        return g_spool.SeekHandle(file, pos);
    }
    return g_orig_seek(file, pos);
}

int64_t __fastcall DetourPhysfsFileLength(void* file) {
    if (hoi4_tier2::IsVirtualReadHandle(file)) {
        return hoi4_tier2::VfsFileLength(file);
    }
    if (g_spool.IsSpoolHandle(file)) {
        return g_spool.FileLengthHandle(file);
    }
    return g_orig_file_length(file);
}

int __fastcall DetourPhysfsClose(void* file) {
    if (hoi4_tier2::IsVirtualReadHandle(file)) {
        return hoi4_tier2::VfsClose(file);
    }
    if (g_spool.IsSpoolHandle(file)) {
        return g_spool.CloseSpoolHandle(file);
    }
    return g_orig_close(file);
}

void* __fastcall DetourPhysfsOpenRead(const char* fname) {
    if (g_tier2_vfs_ready.load(std::memory_order_acquire) && hoi4_tier2::IsVirtualVfsPath(fname)) {
        if (void* vh = hoi4_tier2::VfsOpenRead(fname)) {
            return vh;
        }
    }
    MaybeUnifiedBarrierAscii(fname);
    return g_orig_open_read(fname);
}

int64_t __fastcall DetourPhysfsReadBytes(void* file, void* buf, uint64_t len) {
    if (hoi4_tier2::IsVirtualReadHandle(file)) {
        return hoi4_tier2::VfsReadBytes(file, buf, len);
    }
    return g_orig_read_bytes(file, buf, len);
}

int64_t __fastcall DetourPhysfsRead(void* file, void* buf, uint32_t obj_sz, uint32_t obj_cnt) {
    if (hoi4_tier2::IsVirtualReadHandle(file)) {
        return hoi4_tier2::VfsReadLegacy(file, buf, obj_sz, obj_cnt);
    }
    return g_orig_read(file, buf, obj_sz, obj_cnt);
}

int __fastcall DetourPhysfsEof(void* file) {
    if (hoi4_tier2::IsVirtualReadHandle(file)) {
        return hoi4_tier2::VfsEof(file);
    }
    return g_orig_eof(file);
}

void* __fastcall DetourPhysfsOpenAppend(const char* fname) {
    MaybeUnifiedBarrierAscii(fname);
    return g_orig_open_append(fname);
}

int __fastcall DetourPhysfsDelete(const char* fname) {
    MaybeUnifiedBarrierAscii(fname);
    return g_orig_delete(fname);
}

int __fastcall DetourPhysfsStat(const char* fname, void* st) {
    if (g_tier2_vfs_ready.load(std::memory_order_acquire) && hoi4_tier2::IsVirtualVfsPath(fname)) {
        return hoi4_tier2::VfsStat(fname, st);
    }
    MaybeUnifiedBarrierAscii(fname);
    return g_orig_stat(fname, st);
}

int __fastcall DetourPhysfsExists(const char* fname) {
    if (g_tier2_vfs_ready.load(std::memory_order_acquire) && hoi4_tier2::IsVirtualVfsPath(fname)) {
        return hoi4_tier2::VfsExists(fname);
    }
    MaybeUnifiedBarrierAscii(fname);
    return g_orig_exists(fname);
}

const char* __fastcall DetourPhysfsGetRealDir(const char* fname) {
    MaybeUnifiedBarrierAscii(fname);
    return g_orig_get_real_dir(fname);
}

void* __fastcall DetourPhysfsFindDir(const char* fname) {
    MaybeUnifiedBarrierAscii(fname);
    return g_orig_find_dir(fname);
}

struct EnumWrapCtx {
    FnPhysfsEnumCb orig_cb;
    void*          orig_data;
    const char*    virtual_fname;
    bool           saw_virtual;
    bool           stopped_or_error;
};

int __fastcall Tier2EnumWrapCb(void* data, const char* origdir, const char* fname,
                               int file_type, std::string&& real_path) {
    auto* ctx = static_cast<EnumWrapCtx*>(data);
    if (fname && ctx->virtual_fname && _stricmp(fname, ctx->virtual_fname) == 0) {
        ctx->saw_virtual = true;
    }
    const int r = ctx->orig_cb(ctx->orig_data, origdir, fname, file_type, std::move(real_path));
    if (r != 1) {
        ctx->stopped_or_error = true;
    }
    return r;
}

int __fastcall DetourPhysfsEnumerate(const char* dir, void* cb, void* data) {
    MaybeUnifiedBarrierAscii(dir);
    const char* vname = (cb && g_tier2_vfs_ready.load(std::memory_order_acquire))
        ? hoi4_tier2::GetVirtualFileNameForDir(dir) : nullptr;
    if (vname) {
        EnumWrapCtx ctx{ reinterpret_cast<FnPhysfsEnumCb>(cb), data, vname, false, false };
        const int res = g_orig_enumerate(dir, reinterpret_cast<void*>(&Tier2EnumWrapCb), &ctx);
        if (res != 0 && !ctx.saw_virtual && !ctx.stopped_or_error) {
            hoi4_tier2::VfsRecordEnumInjection();
            t_tier2_enum_injected = true;
            // Empty SSO std::string (size=0, cap=15): zero heap allocation / zero cross-CRT free on move.
            std::string empty_real_path;
            const int cb_res = ctx.orig_cb(ctx.orig_data, dir, vname,
                                           0 /* PHYSFS_FILETYPE_REGULAR */, std::move(empty_real_path));
            if (cb_res < 0) return 0;
        }
        return res;
    }
    return g_orig_enumerate(dir, cb, data);
}

char** __fastcall DetourPhysfsEnumFiles(const char* dir) {
    MaybeUnifiedBarrierAscii(dir);
    const bool want_inject = g_tier2_vfs_ready.load(std::memory_order_acquire) &&
                             (hoi4_tier2::GetVirtualFileNameForDir(dir) != nullptr);
    const bool prev_flag = t_tier2_enum_injected;
    if (want_inject) t_tier2_enum_injected = false;

    char** list = g_orig_enum_files(dir);
    const bool already_injected = t_tier2_enum_injected;
    t_tier2_enum_injected = prev_flag;

    if (want_inject && !already_injected && list && g_orig_free_list) {
        if (char** cloned = hoi4_tier2::VfsCloneEnumFilesWithVirtual(dir, list)) {
            g_orig_free_list(list);
            return cloned;
        }
    }
    return list;
}

void __fastcall DetourPhysfsFreeList(void* list_var) {
    if (hoi4_tier2::VfsTryFreeClonedEnumList(list_var)) {
        return;
    }
    if (g_orig_free_list) {
        g_orig_free_list(list_var);
    }
}

int __fastcall DetourPhysfsDeinit() {
    FlushSaveSpoolBarrier();
    return g_orig_deinit ? g_orig_deinit() : 1;
}

BOOL WINAPI DetourMoveFileExW(LPCWSTR lpExisting, LPCWSTR lpNew, DWORD dwFlags) {
    MaybeUnifiedBarrierWide(lpExisting);
    MaybeUnifiedBarrierWide(lpNew);
    const FnMoveFileExW orig = g_orig_move_file_ex_w.load(std::memory_order_acquire);
    return orig ? orig(lpExisting, lpNew, dwFlags) : FALSE;
}

BOOL WINAPI DetourDeleteFileW(LPCWSTR lpFileName) {
    MaybeUnifiedBarrierWide(lpFileName);
    const FnDeleteFileW orig = g_orig_delete_file_w.load(std::memory_order_acquire);
    return orig ? orig(lpFileName) : FALSE;
}

void WINAPI DetourExitProcess(UINT uExitCode) {
    g_unified_spool_active.store(false, std::memory_order_release);
    FlushSaveSpoolBarrier();
    const FnExitProcess orig = g_orig_exit_process.load(std::memory_order_acquire);
    if (orig) {
        orig(uExitCode);
    }
}

} // namespace

bool IsLocalHoi4SavePath(const char* fname) noexcept {
    return ckit::save::IsLocalSavePath<512, false>(fname, ".hoi4", ".tmp");
}

bool IsSpoolHandle(const void* file) noexcept {
    return g_spool.IsSpoolHandle(file);
}

bool InitSaveAccel(uintptr_t host_base, const SaveAccelConfig& cfg) {
    if ((!cfg.async_save_spool && !cfg.enable_tier2_vfs) || !host_base) return false;

    if (!cfg.enable_tier2_vfs) {
        if (!cfg.async_save_spool) return false;
#ifndef CKIT_SAVE_COMMIT_RESULTS_VERSION
        if (cfg.log_channel != eng::log::kInvalidChannel)
            eng::log::AppendLine(cfg.log_channel, "[SAVE] Native saves retained: SDK lacks async commit error handling.");
        return false;
#else
        ckit::save::LocalSaveOptions local{};
        local.async_save_spool     = cfg.async_save_spool;
        local.skip_set_buffer_hook = cfg.skip_set_buffer_hook;
        local.is_mp_active_fn      = cfg.is_mp_active_fn;
        local.log_channel          = cfg.log_channel;
        local.confirm_all_writes   = cfg.confirm_all_writes;
        return g_spool.InstallHooks(host_base, ckit::save::LocalSpoolConfig(
            local, &IsLocalHoi4SavePath, 512u * 1024u * 1024u, false));
#endif
    }

    g_unified_mode.store(true, std::memory_order_release);
    g_is_mp_active_fn = cfg.is_mp_active_fn;
    g_spool.ConfigureLimits(512u * 1024u * 1024u, 4u * 1024u * 1024u);

    void* p_open_write   = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_openWrite",      "?PHYSFS_openWrite@@");
    void* p_write_bytes  = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_writeBytes",     "?PHYSFS_writeBytes@@");
    void* p_write        = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_write",          "?PHYSFS_write@@");
    void* p_flush        = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_flush",          "?PHYSFS_flush@@");
    void* p_set_buffer   = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_setBuffer",      "?PHYSFS_setBuffer@@");
    void* p_tell         = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_tell",           "?PHYSFS_tell@@");
    void* p_seek         = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_seek",           "?PHYSFS_seek@@");
    void* p_file_len     = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_fileLength",     "?PHYSFS_fileLength@@");
    void* p_close        = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_close",          "?PHYSFS_close@@");
    void* p_get_wdir     = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_getWriteDir",    "?PHYSFS_getWriteDir@@");
    void* p_open_read    = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_openRead",       "?PHYSFS_openRead@@");
    void* p_read_bytes   = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_readBytes",      "?PHYSFS_readBytes@@");
    void* p_read         = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_read",           "?PHYSFS_read@@");
    void* p_eof          = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_eof",            "?PHYSFS_eof@@");
    void* p_open_append  = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_openAppend",     "?PHYSFS_openAppend@@");
    void* p_delete       = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_delete",         "?PHYSFS_delete@@");
    void* p_stat         = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_stat",           "?PHYSFS_stat@@");
    void* p_exists       = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_exists",         "?PHYSFS_exists@@");
    void* p_get_real_dir = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_getRealDir",     "?PHYSFS_getRealDir@@");
    void* p_enumerate    = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_enumerate",      "?PHYSFS_enumerate@@");
    void* p_enum_files   = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_enumerateFiles", "?PHYSFS_enumerateFiles@@");
    void* p_free_list    = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_freeList",       "?PHYSFS_freeList@@");
    void* p_deinit       = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_deinit",         "?PHYSFS_deinit@@");

    uint32_t hooks = 0u;
    void* orig = nullptr;
    bool hooked_do_open = false;
    bool spool_ready = false;

    if (cfg.async_save_spool &&
        p_open_write && p_write_bytes && p_write && p_flush &&
        p_tell && p_seek && p_file_len && p_close && p_get_wdir) {
        bool ok = true;
        if (void* p_do_open = DecodeTailJmpDoOpenWrite(p_open_write)) {
            if (InstallExportHook("PHYSFS_doOpenWrite(SaveSpool)", p_do_open, reinterpret_cast<void*>(&DetourPhysfsDoOpenWrite), &orig)) {
                g_orig_do_open_write = reinterpret_cast<FnPhysfsDoOpenWrite>(orig); ++hooks;
                hooked_do_open = true;
            } else {
                ok = false;
            }
        } else {
            if (InstallExportHook("PHYSFS_openWrite(SaveSpool)", p_open_write, reinterpret_cast<void*>(&DetourPhysfsOpenWrite), &orig)) {
                g_orig_open_write = reinterpret_cast<FnPhysfsOpenWrite>(orig); ++hooks;
            } else {
                ok = false;
            }
        }
        if (ok && InstallExportHook("PHYSFS_writeBytes(SaveSpool)", p_write_bytes, reinterpret_cast<void*>(&DetourPhysfsWriteBytes), &orig)) {
            g_orig_write_bytes = reinterpret_cast<FnPhysfsWriteBytes>(orig); ++hooks;
        } else ok = false;
        if (ok && InstallExportHook("PHYSFS_write(SaveSpool)", p_write, reinterpret_cast<void*>(&DetourPhysfsWrite), &orig)) {
            g_orig_write = reinterpret_cast<FnPhysfsWrite>(orig); ++hooks;
        } else ok = false;
        if (ok && InstallExportHook("PHYSFS_flush(SaveSpool)", p_flush, reinterpret_cast<void*>(&DetourPhysfsFlush), &orig)) {
            g_orig_flush = reinterpret_cast<FnPhysfsFlush>(orig); ++hooks;
        } else ok = false;
        g_get_write_dir = reinterpret_cast<FnPhysfsGetWriteDir>(p_get_wdir);
        spool_ready = ok;
    }

    if (!cfg.skip_set_buffer_hook && p_set_buffer &&
        InstallExportHook("PHYSFS_setBuffer(PhysfsLayer)", p_set_buffer, reinterpret_cast<void*>(&DetourPhysfsSetBuffer), &orig)) {
        g_orig_set_buffer = reinterpret_cast<FnPhysfsSetBuffer>(orig); ++hooks;
    }

    if (p_tell && InstallExportHook("PHYSFS_tell(PhysfsLayer)", p_tell, reinterpret_cast<void*>(&DetourPhysfsTell), &orig)) {
        g_orig_tell = reinterpret_cast<FnPhysfsTell>(orig); ++hooks;
    } else spool_ready = false;
    if (p_seek && InstallExportHook("PHYSFS_seek(PhysfsLayer)", p_seek, reinterpret_cast<void*>(&DetourPhysfsSeek), &orig)) {
        g_orig_seek = reinterpret_cast<FnPhysfsSeek>(orig); ++hooks;
    } else spool_ready = false;
    if (p_file_len && InstallExportHook("PHYSFS_fileLength(PhysfsLayer)", p_file_len, reinterpret_cast<void*>(&DetourPhysfsFileLength), &orig)) {
        g_orig_file_length = reinterpret_cast<FnPhysfsFileLength>(orig); ++hooks;
    } else spool_ready = false;
    if (p_close && InstallExportHook("PHYSFS_close(PhysfsLayer)", p_close, reinterpret_cast<void*>(&DetourPhysfsClose), &orig)) {
        g_orig_close = reinterpret_cast<FnPhysfsClose>(orig); ++hooks;
    } else spool_ready = false;

    if (p_open_read && InstallExportHook("PHYSFS_openRead(PhysfsLayer)", p_open_read, reinterpret_cast<void*>(&DetourPhysfsOpenRead), &orig)) {
        g_orig_open_read = reinterpret_cast<FnPhysfsOpenRead>(orig); ++hooks;
    }
    if (p_read_bytes && InstallExportHook("PHYSFS_readBytes(Tier2Vfs)", p_read_bytes, reinterpret_cast<void*>(&DetourPhysfsReadBytes), &orig)) {
        g_orig_read_bytes = reinterpret_cast<FnPhysfsReadBytes>(orig); ++hooks;
    }
    if (p_read && InstallExportHook("PHYSFS_read(Tier2Vfs)", p_read, reinterpret_cast<void*>(&DetourPhysfsRead), &orig)) {
        g_orig_read = reinterpret_cast<FnPhysfsRead>(orig); ++hooks;
    }
    if (p_eof && InstallExportHook("PHYSFS_eof(Tier2Vfs)", p_eof, reinterpret_cast<void*>(&DetourPhysfsEof), &orig)) {
        g_orig_eof = reinterpret_cast<FnPhysfsEof>(orig); ++hooks;
    }
    if (p_free_list && InstallExportHook("PHYSFS_freeList(Tier2Vfs)", p_free_list, reinterpret_cast<void*>(&DetourPhysfsFreeList), &orig)) {
        g_orig_free_list = reinterpret_cast<FnPhysfsFreeList>(orig); ++hooks;
    }
    if (spool_ready && !hooked_do_open && p_open_append && InstallExportHook("PHYSFS_openAppend(SaveBarrier)", p_open_append, reinterpret_cast<void*>(&DetourPhysfsOpenAppend), &orig)) {
        g_orig_open_append = reinterpret_cast<FnPhysfsOpenAppend>(orig); ++hooks;
    }
    if (spool_ready && p_delete && InstallExportHook("PHYSFS_delete(SaveBarrier)", p_delete, reinterpret_cast<void*>(&DetourPhysfsDelete), &orig)) {
        g_orig_delete = reinterpret_cast<FnPhysfsDelete>(orig); ++hooks;
    }
    if (p_stat && InstallExportHook("PHYSFS_stat(PhysfsLayer)", p_stat, reinterpret_cast<void*>(&DetourPhysfsStat), &orig)) {
        g_orig_stat = reinterpret_cast<FnPhysfsStat>(orig); ++hooks;
    }
    if (p_exists && InstallExportHook("PHYSFS_exists(PhysfsLayer)", p_exists, reinterpret_cast<void*>(&DetourPhysfsExists), &orig)) {
        g_orig_exists = reinterpret_cast<FnPhysfsExists>(orig); ++hooks;
    }
    if (spool_ready) {
        void* p_find_exists = DecodeSubRsp28CallHelper(p_exists);
        void* p_find_real   = DecodeSubRsp28CallHelper(p_get_real_dir);
        bool hooked_find_dir = false;
        if (p_find_exists && p_find_exists == p_find_real) {
            if (InstallExportHook("PHYSFS_findDir(SaveBarrier)", p_find_exists, reinterpret_cast<void*>(&DetourPhysfsFindDir), &orig)) {
                g_orig_find_dir = reinterpret_cast<FnPhysfsFindDir>(orig); ++hooks;
                hooked_find_dir = true;
            }
        }
        if (!hooked_find_dir && p_get_real_dir &&
            InstallExportHook("PHYSFS_getRealDir(SaveBarrier)", p_get_real_dir, reinterpret_cast<void*>(&DetourPhysfsGetRealDir), &orig)) {
            g_orig_get_real_dir = reinterpret_cast<FnPhysfsGetRealDir>(orig); ++hooks;
        }
    }
    if (p_enumerate && InstallExportHook("PHYSFS_enumerate(PhysfsLayer)", p_enumerate, reinterpret_cast<void*>(&DetourPhysfsEnumerate), &orig)) {
        g_orig_enumerate = reinterpret_cast<FnPhysfsEnumerate>(orig); ++hooks;
    }
    if (p_enum_files && InstallExportHook("PHYSFS_enumerateFiles(PhysfsLayer)", p_enum_files, reinterpret_cast<void*>(&DetourPhysfsEnumFiles), &orig)) {
        g_orig_enum_files = reinterpret_cast<FnPhysfsEnumFiles>(orig); ++hooks;
    }
    if (spool_ready && p_deinit && InstallExportHook("PHYSFS_deinit(SaveBarrier)", p_deinit, reinterpret_cast<void*>(&DetourPhysfsDeinit), &orig)) {
        g_orig_deinit = reinterpret_cast<FnPhysfsDeinit>(orig); ++hooks;
    }

    if (spool_ready) {
        {
            const uintptr_t slot = eng::patch::ResolveIatSlotSafe(host_base, "kernel32.dll", "MoveFileExW");
            void* pre = nullptr;
            if (slot && eng::patch::SafeReadBytes(slot, &pre, sizeof(pre)) && pre) {
                g_orig_move_file_ex_w.store(reinterpret_cast<FnMoveFileExW>(pre), std::memory_order_release);
                void* iat_orig = pre;
                if (eng::patch::InstallIatHook("IAT!MoveFileExW(SaveBarrier)", host_base, "kernel32.dll", "MoveFileExW",
                                               reinterpret_cast<void*>(&DetourMoveFileExW), &iat_orig, true)) {
                    if (iat_orig) g_orig_move_file_ex_w.store(reinterpret_cast<FnMoveFileExW>(iat_orig), std::memory_order_release);
                    ++hooks;
                }
            }
        }
        {
            const uintptr_t slot = eng::patch::ResolveIatSlotSafe(host_base, "kernel32.dll", "DeleteFileW");
            void* pre = nullptr;
            if (slot && eng::patch::SafeReadBytes(slot, &pre, sizeof(pre)) && pre) {
                g_orig_delete_file_w.store(reinterpret_cast<FnDeleteFileW>(pre), std::memory_order_release);
                void* iat_orig = pre;
                if (eng::patch::InstallIatHook("IAT!DeleteFileW(SaveBarrier)", host_base, "kernel32.dll", "DeleteFileW",
                                               reinterpret_cast<void*>(&DetourDeleteFileW), &iat_orig, true)) {
                    if (iat_orig) g_orig_delete_file_w.store(reinterpret_cast<FnDeleteFileW>(iat_orig), std::memory_order_release);
                    ++hooks;
                }
            }
        }
        {
            const uintptr_t slot = eng::patch::ResolveIatSlotSafe(host_base, "kernel32.dll", "ExitProcess");
            void* pre = nullptr;
            if (slot && eng::patch::SafeReadBytes(slot, &pre, sizeof(pre)) && pre) {
                g_orig_exit_process.store(reinterpret_cast<FnExitProcess>(pre), std::memory_order_release);
                void* iat_orig = pre;
                if (eng::patch::InstallIatHook("IAT!ExitProcess(SaveBarrier)", host_base, "kernel32.dll", "ExitProcess",
                                               reinterpret_cast<void*>(&DetourExitProcess), &iat_orig, true)) {
                    if (iat_orig) g_orig_exit_process.store(reinterpret_cast<FnExitProcess>(iat_orig), std::memory_order_release);
                    ++hooks;
                }
            }
        }

        ckit::vfs::SetSaveGamesBarrierCallback([]() noexcept { (void)FlushSaveSpoolBarrier(); });
        g_unified_vfs_barrier_registered.store(true, std::memory_order_release);
    }

    const bool tier2_vfs_ready =
        g_orig_open_read != nullptr &&
        (g_orig_read_bytes != nullptr || g_orig_read != nullptr) &&
        g_orig_eof != nullptr &&
        g_orig_tell != nullptr &&
        g_orig_seek != nullptr &&
        g_orig_file_length != nullptr &&
        g_orig_close != nullptr &&
        g_orig_stat != nullptr &&
        g_orig_exists != nullptr &&
        (g_orig_enumerate != nullptr || (g_orig_enum_files != nullptr && g_orig_free_list != nullptr));
    g_tier2_vfs_ready.store(tier2_vfs_ready, std::memory_order_release);
    if (!tier2_vfs_ready) {
        hoi4_tier2::SetVfsHooksReady(false);
    }

    g_unified_hooks_installed.store(hooks, std::memory_order_release);
    g_unified_spool_active.store(spool_ready, std::memory_order_release);
    return spool_ready || tier2_vfs_ready;
}

bool FlushSaveSpoolBarrier() noexcept {
    return g_spool.FlushBarrierTimeout(UINT32_MAX);
}

void ShutdownSaveAccel(bool process_terminating) noexcept {
    g_unified_spool_active.store(false, std::memory_order_release);
    g_tier2_vfs_ready.store(false, std::memory_order_release);
    if (g_unified_vfs_barrier_registered.exchange(false, std::memory_order_acq_rel)) {
        ckit::vfs::SetSaveGamesBarrierCallback(nullptr);
    }
    g_spool.Shutdown(process_terminating);
}

SaveAccelStats GetSaveAccelStats() noexcept {
    const auto st = g_spool.Stats();
    SaveAccelStats out{};
    if (g_unified_mode.load(std::memory_order_acquire)) {
        out.active          = g_unified_spool_active.load(std::memory_order_acquire) || st.active;
        out.hooks_installed = g_unified_hooks_installed.load(std::memory_order_relaxed);
    } else {
        out.active          = st.active;
        out.hooks_installed = st.hooks_installed;
    }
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
