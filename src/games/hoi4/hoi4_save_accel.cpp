#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "hoi4_save_accel.h"
#include "hoi4_tier2.h"
#include "async_commit_spool.h"
#include "physfs_vfs_cache.h"
#include "hook_util.h"
#include "x64_len_dec.h"
#include <atomic>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace hoi4_save {

namespace {

using FnPhysfsOpenWrite   = void*(__fastcall*)(const char* fname);
using FnPhysfsWriteBytes  = int64_t(__fastcall*)(void* file, const void* buf, uint64_t len);
using FnPhysfsWrite       = int64_t(__fastcall*)(void* file, const void* buf, uint32_t obj_sz, uint32_t obj_cnt);
using FnPhysfsFlush       = int(__fastcall*)(void* file);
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

struct SpoolWriteHandle {
    std::wstring         target_path;
    std::vector<uint8_t> buf;
    uint64_t             pos = 0u;
    bool                 overflowed = false;
};

constexpr size_t kMaxSpoolSaveBytes = 512u * 1024u * 1024u;

eng::save::AsyncCommitSpool g_spool{8u};
SRWLOCK                     g_handles_lock = SRWLOCK_INIT;
std::unordered_map<const void*, SpoolWriteHandle*> g_handles;
std::atomic<uint32_t>       g_active_handles{0u};
std::atomic<uint32_t>       g_pending_commits{0u};
std::atomic<uint64_t>       g_barrier_flushes{0u};
std::atomic<bool>           g_active{false};
std::atomic<bool>           g_tier2_vfs_ready{false};
std::atomic<uint32_t>       g_hooks_installed{0u};
bool                      (*g_is_mp_active_fn)() noexcept = nullptr;

FnPhysfsOpenWrite   g_orig_open_write   = nullptr;
FnPhysfsDoOpenWrite g_orig_do_open_write = nullptr;
FnPhysfsWriteBytes  g_orig_write_bytes  = nullptr;
FnPhysfsWrite       g_orig_write        = nullptr;
FnPhysfsFlush       g_orig_flush        = nullptr;
FnPhysfsTell        g_orig_tell         = nullptr;
FnPhysfsSeek        g_orig_seek         = nullptr;
FnPhysfsFileLength  g_orig_file_length  = nullptr;
FnPhysfsClose       g_orig_close        = nullptr;
FnPhysfsGetWriteDir g_get_write_dir     = nullptr;
FnPhysfsOpenRead    g_orig_open_read    = nullptr;
FnPhysfsReadBytes   g_orig_read_bytes   = nullptr;
FnPhysfsRead        g_orig_read         = nullptr;
FnPhysfsEof         g_orig_eof          = nullptr;
FnPhysfsOpenAppend  g_orig_open_append  = nullptr;
FnPhysfsDelete      g_orig_delete       = nullptr;
FnPhysfsStat        g_orig_stat         = nullptr;
FnPhysfsExists      g_orig_exists       = nullptr;
FnPhysfsEnumerate   g_orig_enumerate    = nullptr;
FnPhysfsEnumFiles   g_orig_enum_files   = nullptr;
FnPhysfsFreeList    g_orig_free_list    = nullptr;
FnPhysfsDeinit      g_orig_deinit       = nullptr;
thread_local bool   t_tier2_enum_injected = false;
std::atomic<FnMoveFileExW> g_orig_move_file_ex_w{nullptr};
std::atomic<FnDeleteFileW> g_orig_delete_file_w{nullptr};
std::atomic<FnExitProcess> g_orig_exit_process{nullptr};

inline char ToLowerAscii(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
}

bool ContainsSaveGamesAscii(const char* s) noexcept {
    if (!s || !s[0]) return true; // Empty/root enum may list save games dir
    if ((s[0] == '/' || s[0] == '\\') && s[1] == '\0') return true;
    static constexpr char kNeedle[] = "save games";
    constexpr size_t kN = sizeof(kNeedle) - 1u;
    for (const char* p = s; *p; ++p) {
        size_t k = 0u;
        while (k < kN && p[k] && ToLowerAscii(p[k]) == kNeedle[k]) ++k;
        if (k == kN) return true;
    }
    return false;
}

bool ContainsSaveGamesWide(LPCWSTR s) noexcept {
    if (!s) return false;
    static constexpr char kNeedle[] = "save games";
    constexpr size_t kN = sizeof(kNeedle) - 1u;
    for (const wchar_t* p = s; *p; ++p) {
        size_t k = 0u;
        while (k < kN && p[k]) {
            wchar_t wc = p[k];
            if (wc >= L'A' && wc <= L'Z') wc = static_cast<wchar_t>(wc + 32);
            if (wc != static_cast<wchar_t>(kNeedle[k])) break;
            ++k;
        }
        if (k == kN) return true;
    }
    return false;
}

bool Utf8ToWide(const char* src, std::wstring& out) {
    out.clear();
    if (!src || !src[0]) return false;
    const int n = MultiByteToWideChar(CP_UTF8, 0, src, -1, nullptr, 0);
    if (n <= 1) return false;
    out.resize(static_cast<size_t>(n - 1));
    return MultiByteToWideChar(CP_UTF8, 0, src, -1, out.data(), n) == n;
}

bool BuildTargetSavePathW(const char* write_dir, const char* rel_fname, std::wstring& out) {
    std::wstring wdir, wrel;
    if (!Utf8ToWide(write_dir, wdir) || !Utf8ToWide(rel_fname, wrel)) return false;
    for (wchar_t& ch : wdir) {
        if (ch == L'/') ch = L'\\';
    }
    while (!wdir.empty() && wdir.back() == L'\\') wdir.pop_back();
    size_t start = 0u;
    while (start < wrel.size() && (wrel[start] == L'/' || wrel[start] == L'\\')) ++start;
    if (start >= wrel.size()) return false;
    std::wstring norm_rel = wrel.substr(start);
    for (wchar_t& ch : norm_rel) {
        if (ch == L'/') ch = L'\\';
    }
    out = wdir + L'\\' + norm_rel;
    return !out.empty();
}

void EnsureParentDirExistsW(const std::wstring& file_path) {
    const size_t slash = file_path.rfind(L'\\');
    if (slash == std::wstring::npos || slash <= 2u) return;
    std::wstring dir = file_path.substr(0u, slash);
    CreateDirectoryW(dir.c_str(), nullptr);
}

SpoolWriteHandle* LookupSpoolHandle(const void* file) noexcept {
    if (!file || g_active_handles.load(std::memory_order_acquire) == 0u) return nullptr;
    AcquireSRWLockShared(&g_handles_lock);
    auto it = g_handles.find(file);
    SpoolWriteHandle* h = (it != g_handles.end()) ? it->second : nullptr;
    ReleaseSRWLockShared(&g_handles_lock);
    return h;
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
            nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return nullptr;
        const uint32_t img_sz = nt->OptionalHeader.SizeOfImage;
        const auto& dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        if (!dd.VirtualAddress || dd.Size < sizeof(IMAGE_EXPORT_DIRECTORY) ||
            dd.VirtualAddress >= img_sz) return nullptr;
        const auto* exp = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(host_base + dd.VirtualAddress);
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
            bool eq = (plain && std::strcmp(sym, plain) == 0) ||
                      (mangled_prefix && std::strncmp(sym, mangled_prefix, mlen) == 0);
            if (!eq) continue;
            ++matches;
            if (matches > 1u) return nullptr; // Fail closed on overloaded export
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

void* __fastcall DetourPhysfsOpenWrite(const char* fname) {
    const bool mp_active = g_is_mp_active_fn ? g_is_mp_active_fn() : false;
    if (g_active.load(std::memory_order_acquire) &&
        fname && g_get_write_dir &&
        !mp_active &&
        IsLocalHoi4SavePath(fname)) {
        const char* wdir = g_get_write_dir();
        std::wstring full_target;
        if (wdir && wdir[0] && BuildTargetSavePathW(wdir, fname, full_target)) {
            EnsureParentDirExistsW(full_target);
            auto* h = new (std::nothrow) SpoolWriteHandle();
            if (h) {
                h->target_path = std::move(full_target);
                h->buf.reserve(4u * 1024u * 1024u);
                AcquireSRWLockExclusive(&g_handles_lock);
                g_handles.emplace(h, h);
                g_active_handles.fetch_add(1u, std::memory_order_release);
                ReleaseSRWLockExclusive(&g_handles_lock);
                return static_cast<void*>(h);
            }
        }
    }
    if (g_pending_commits.load(std::memory_order_acquire) != 0u && ContainsSaveGamesAscii(fname)) {
        FlushSaveSpoolBarrier();
    }
    return g_orig_open_write(fname);
}

// HOI4 compiles PHYSFS_openWrite as `xor edx, edx; jmp doOpenWrite` and PHYSFS_openAppend as `mov edx, 1; jmp doOpenWrite`.
void* __fastcall DetourPhysfsDoOpenWrite(const char* fname, int appending) {
    if (appending == 0) {
        const bool mp_active = g_is_mp_active_fn ? g_is_mp_active_fn() : false;
        if (g_active.load(std::memory_order_acquire) &&
            fname && g_get_write_dir &&
            !mp_active &&
            IsLocalHoi4SavePath(fname)) {
            const char* wdir = g_get_write_dir();
            std::wstring full_target;
            if (wdir && wdir[0] && BuildTargetSavePathW(wdir, fname, full_target)) {
                EnsureParentDirExistsW(full_target);
                auto* h = new (std::nothrow) SpoolWriteHandle();
                if (h) {
                    h->target_path = std::move(full_target);
                    h->buf.reserve(4u * 1024u * 1024u);
                    AcquireSRWLockExclusive(&g_handles_lock);
                    g_handles.emplace(h, h);
                    g_active_handles.fetch_add(1u, std::memory_order_release);
                    ReleaseSRWLockExclusive(&g_handles_lock);
                    return static_cast<void*>(h);
                }
            }
        }
    }
    if (g_pending_commits.load(std::memory_order_acquire) != 0u && ContainsSaveGamesAscii(fname)) {
        FlushSaveSpoolBarrier();
    }
    return g_orig_do_open_write(fname, appending);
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

int64_t __fastcall DetourPhysfsWriteBytes(void* file, const void* buf, uint64_t len) {
    if (SpoolWriteHandle* h = LookupSpoolHandle(file)) {
        if (len == 0u) return 0;
        if (!buf || h->overflowed) return -1;
        const uint64_t end_pos = h->pos + len;
        if (end_pos < h->pos || end_pos > kMaxSpoolSaveBytes) {
            h->overflowed = true;
            return -1;
        }
        try {
            if (end_pos > h->buf.size()) {
                h->buf.resize(static_cast<size_t>(end_pos));
            }
            std::memcpy(h->buf.data() + static_cast<size_t>(h->pos), buf, static_cast<size_t>(len));
            h->pos = end_pos;
            return static_cast<int64_t>(len);
        } catch (...) {
            h->overflowed = true;
            return -1;
        }
    }
    return g_orig_write_bytes(file, buf, len);
}

int64_t __fastcall DetourPhysfsWrite(void* file, const void* buf, uint32_t obj_sz, uint32_t obj_cnt) {
    if (SpoolWriteHandle* h = LookupSpoolHandle(file)) {
        if (obj_sz == 0u || obj_cnt == 0u) return 0;
        const uint64_t total = static_cast<uint64_t>(obj_sz) * static_cast<uint64_t>(obj_cnt);
        const int64_t written = DetourPhysfsWriteBytes(file, buf, total);
        return (written == static_cast<int64_t>(total)) ? static_cast<int64_t>(obj_cnt) : -1;
    }
    return g_orig_write(file, buf, obj_sz, obj_cnt);
}

int __fastcall DetourPhysfsFlush(void* file) {
    if (hoi4_tier2::IsVirtualReadHandle(file)) return 1;
    if (LookupSpoolHandle(file)) return 1;
    return g_orig_flush(file);
}

int64_t __fastcall DetourPhysfsTell(void* file) {
    if (hoi4_tier2::IsVirtualReadHandle(file)) {
        return hoi4_tier2::VfsTell(file);
    }
    if (SpoolWriteHandle* h = LookupSpoolHandle(file)) {
        return static_cast<int64_t>(h->pos);
    }
    return g_orig_tell(file);
}

int __fastcall DetourPhysfsSeek(void* file, uint64_t pos) {
    if (hoi4_tier2::IsVirtualReadHandle(file)) {
        return hoi4_tier2::VfsSeek(file, pos);
    }
    if (SpoolWriteHandle* h = LookupSpoolHandle(file)) {
        if (pos > kMaxSpoolSaveBytes) return 0;
        try {
            if (pos > h->buf.size()) {
                h->buf.resize(static_cast<size_t>(pos), 0u);
            }
            h->pos = pos;
            return 1;
        } catch (...) {
            return 0;
        }
    }
    return g_orig_seek(file, pos);
}

int64_t __fastcall DetourPhysfsFileLength(void* file) {
    if (hoi4_tier2::IsVirtualReadHandle(file)) {
        return hoi4_tier2::VfsFileLength(file);
    }
    if (SpoolWriteHandle* h = LookupSpoolHandle(file)) {
        return static_cast<int64_t>(h->buf.size());
    }
    return g_orig_file_length(file);
}

int __fastcall DetourPhysfsClose(void* file) {
    if (hoi4_tier2::IsVirtualReadHandle(file)) {
        return hoi4_tier2::VfsClose(file);
    }
    SpoolWriteHandle* h = nullptr;
    if (file && g_active_handles.load(std::memory_order_acquire) != 0u) {
        AcquireSRWLockExclusive(&g_handles_lock);
        auto it = g_handles.find(file);
        if (it != g_handles.end()) {
            h = it->second;
            g_handles.erase(it);
            g_active_handles.fetch_sub(1u, std::memory_order_release);
        }
        ReleaseSRWLockExclusive(&g_handles_lock);
    }
    if (!h) {
        return g_orig_close(file);
    }

    bool ok = false;
    if (!h->overflowed) {
        eng::save::ShardedSavePayload payload{};
        payload.shards.resize(1u);
        payload.shards[0].bytes       = std::move(h->buf);
        payload.shards[0].start_index = 0u;
        payload.shards[0].end_index   = 1u;

        eng::save::SaveCommitRequest req{};
        req.target_path = std::move(h->target_path);
        req.payload     = std::move(payload);
        req.mode        = eng::save::SaveCommitMode::AsyncBackground;
        g_pending_commits.fetch_add(1u, std::memory_order_acq_rel);
        req.on_complete = [](bool, uint64_t) {
            g_pending_commits.fetch_sub(1u, std::memory_order_release);
        };
        // AsyncCommitSpool::submit invokes on_complete(false, 0) on every failure path.
        ok = g_spool.submit(std::move(req));
    }
    delete h;
    return ok ? 1 : 0;
}

void* __fastcall DetourPhysfsOpenRead(const char* fname) {
    if (g_tier2_vfs_ready.load(std::memory_order_acquire) && hoi4_tier2::IsVirtualVfsPath(fname)) {
        if (void* vh = hoi4_tier2::VfsOpenRead(fname)) {
            return vh;
        }
    }
    if (g_pending_commits.load(std::memory_order_acquire) != 0u && ContainsSaveGamesAscii(fname)) {
        FlushSaveSpoolBarrier();
    }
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
    if (g_pending_commits.load(std::memory_order_acquire) != 0u && ContainsSaveGamesAscii(fname)) {
        FlushSaveSpoolBarrier();
    }
    return g_orig_open_append(fname);
}

int __fastcall DetourPhysfsDelete(const char* fname) {
    if (g_pending_commits.load(std::memory_order_acquire) != 0u && ContainsSaveGamesAscii(fname)) {
        FlushSaveSpoolBarrier();
    }
    return g_orig_delete(fname);
}

int __fastcall DetourPhysfsStat(const char* fname, void* st) {
    if (g_tier2_vfs_ready.load(std::memory_order_acquire) && hoi4_tier2::IsVirtualVfsPath(fname)) {
        return hoi4_tier2::VfsStat(fname, st);
    }
    if (g_pending_commits.load(std::memory_order_acquire) != 0u && ContainsSaveGamesAscii(fname)) {
        FlushSaveSpoolBarrier();
    }
    return g_orig_stat(fname, st);
}

int __fastcall DetourPhysfsExists(const char* fname) {
    if (g_tier2_vfs_ready.load(std::memory_order_acquire) && hoi4_tier2::IsVirtualVfsPath(fname)) {
        return hoi4_tier2::VfsExists(fname);
    }
    if (g_pending_commits.load(std::memory_order_acquire) != 0u && ContainsSaveGamesAscii(fname)) {
        FlushSaveSpoolBarrier();
    }
    return g_orig_exists(fname);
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
    if (g_pending_commits.load(std::memory_order_acquire) != 0u && ContainsSaveGamesAscii(dir)) {
        FlushSaveSpoolBarrier();
    }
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
    if (g_pending_commits.load(std::memory_order_acquire) != 0u && ContainsSaveGamesAscii(dir)) {
        FlushSaveSpoolBarrier();
    }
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
    if (g_pending_commits.load(std::memory_order_acquire) != 0u &&
        (ContainsSaveGamesWide(lpExisting) || ContainsSaveGamesWide(lpNew))) {
        FlushSaveSpoolBarrier();
    }
    const FnMoveFileExW orig = g_orig_move_file_ex_w.load(std::memory_order_acquire);
    return orig ? orig(lpExisting, lpNew, dwFlags) : FALSE;
}

BOOL WINAPI DetourDeleteFileW(LPCWSTR lpFileName) {
    if (g_pending_commits.load(std::memory_order_acquire) != 0u &&
        ContainsSaveGamesWide(lpFileName)) {
        FlushSaveSpoolBarrier();
    }
    const FnDeleteFileW orig = g_orig_delete_file_w.load(std::memory_order_acquire);
    return orig ? orig(lpFileName) : FALSE;
}

void WINAPI DetourExitProcess(UINT uExitCode) {
    g_active.store(false, std::memory_order_release);
    FlushSaveSpoolBarrier();
    const FnExitProcess orig = g_orig_exit_process.load(std::memory_order_acquire);
    if (orig) {
        orig(uExitCode);
    }
}

} // namespace

bool IsLocalHoi4SavePath(const char* fname) noexcept {
    if (!fname || !fname[0]) return false;
    while (*fname == '/' || *fname == '\\') ++fname;

    static constexpr char kPrefix[] = "save games/";
    constexpr size_t kPrefixLen = sizeof(kPrefix) - 1u;
    size_t len = 0u;
    for (const char* p = fname; *p; ++p) {
        if (*p == ':' || *p == '*' || *p == '?') return false;
        if (p[0] == '.' && p[1] == '.') return false;
        ++len;
        if (len > 512u) return false;
    }
    if (len <= kPrefixLen + 5u) return false;

    for (size_t i = 0u; i < kPrefixLen; ++i) {
        char c = ToLowerAscii(fname[i]);
        if (c == '\\') c = '/';
        if (c != kPrefix[i]) return false;
    }

    auto ends_ci = [&](const char* suffix) noexcept -> bool {
        const size_t slen = std::strlen(suffix);
        if (len < kPrefixLen + slen + 1u) return false;
        const char* tail = fname + (len - slen);
        for (size_t i = 0u; i < slen; ++i) {
            if (ToLowerAscii(tail[i]) != suffix[i]) return false;
        }
        return true;
    };
    return ends_ci(".hoi4") || ends_ci(".tmp");
}

bool IsSpoolHandle(const void* file) noexcept {
    return LookupSpoolHandle(file) != nullptr;
}

bool InitSaveAccel(uintptr_t host_base, const SaveAccelConfig& cfg) {
    if ((!cfg.async_save_spool && !cfg.enable_tier2_vfs) || !host_base) return false;
    g_is_mp_active_fn = cfg.is_mp_active_fn;

    void* p_open_write   = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_openWrite",   "?PHYSFS_openWrite@@");
    void* p_write_bytes  = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_writeBytes",  "?PHYSFS_writeBytes@@");
    void* p_write        = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_write",       "?PHYSFS_write@@");
    void* p_flush        = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_flush",       "?PHYSFS_flush@@");
    void* p_tell         = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_tell",        "?PHYSFS_tell@@");
    void* p_seek         = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_seek",        "?PHYSFS_seek@@");
    void* p_file_len     = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_fileLength",  "?PHYSFS_fileLength@@");
    void* p_close        = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_close",       "?PHYSFS_close@@");
    void* p_get_wdir     = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_getWriteDir", "?PHYSFS_getWriteDir@@");
    void* p_open_read    = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_openRead",    "?PHYSFS_openRead@@");
    void* p_read_bytes   = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_readBytes",   "?PHYSFS_readBytes@@");
    void* p_read         = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_read",        "?PHYSFS_read@@");
    void* p_eof          = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_eof",         "?PHYSFS_eof@@");
    void* p_open_append  = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_openAppend",  "?PHYSFS_openAppend@@");
    void* p_delete       = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_delete",      "?PHYSFS_delete@@");
    void* p_stat         = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_stat",        "?PHYSFS_stat@@");
    void* p_exists       = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_exists",      "?PHYSFS_exists@@");
    void* p_enumerate    = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_enumerate",   "?PHYSFS_enumerate@@");
    void* p_enum_files   = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_enumerateFiles", "?PHYSFS_enumerateFiles@@");
    void* p_free_list    = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_freeList",    "?PHYSFS_freeList@@");
    void* p_deinit       = ResolveHostExportByNameOrPrefix(host_base, "PHYSFS_deinit",      "?PHYSFS_deinit@@");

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
    if (cfg.enable_tier2_vfs) {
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
        // Win32 IAT barriers on MoveFileExW & DeleteFileW for atomic temp->final save renames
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
        // Drain queued saves before ExitProcess terminates the spool worker thread.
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

        ckit::vfs::SetSaveGamesBarrierCallback(&FlushSaveSpoolBarrier);
    }

    const bool tier2_vfs_ready =
        cfg.enable_tier2_vfs &&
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
    if (cfg.enable_tier2_vfs && !tier2_vfs_ready) {
        hoi4_tier2::SetVfsHooksReady(false);
    }

    g_hooks_installed.store(hooks, std::memory_order_release);
    g_active.store(spool_ready, std::memory_order_release);
    return spool_ready || tier2_vfs_ready;
}

void FlushSaveSpoolBarrier() noexcept {
    if (g_pending_commits.load(std::memory_order_acquire) != 0u) {
        g_barrier_flushes.fetch_add(1u, std::memory_order_relaxed);
    }
    g_spool.barrier_flush();
}

void ShutdownSaveAccel(bool process_terminating) noexcept {
    g_active.store(false, std::memory_order_release);
    g_tier2_vfs_ready.store(false, std::memory_order_release);
    ckit::vfs::SetSaveGamesBarrierCallback(nullptr);
    g_spool.shutdown(process_terminating);
}

SaveAccelStats GetSaveAccelStats() noexcept {
    SaveAccelStats out{};
    out.hooks_installed = g_hooks_installed.load(std::memory_order_relaxed);
    out.active          = g_active.load(std::memory_order_acquire) || (out.hooks_installed > 0u);
    out.barrier_flushes = g_barrier_flushes.load(std::memory_order_relaxed);
    const auto t = g_spool.telemetry();
    out.commits_submitted   = t.jobs_submitted;
    out.commits_completed   = t.jobs_completed;
    out.commits_failed      = t.jobs_failed;
    out.last_raw_bytes      = t.last_raw_bytes;
    out.last_handoff_us     = t.last_handoff_us;
    out.last_disk_commit_us = t.last_disk_commit_us;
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

    const std::wstring target_path =
        std::wstring(tmp_dir) + L"hoi4_save_barrier_test_" +
        std::to_wstring(GetCurrentProcessId()) + L".hoi4";
    DeleteFileW(target_path.c_str());

    static constexpr char kExpected[] = "HOI4txt\n# async_save_spool quit barrier integrity payload\n";
    constexpr size_t kExpectedLen = sizeof(kExpected) - 1u;

    const auto stats_before = GetSaveAccelStats();
    std::atomic<bool> callback_ok{false};
    std::atomic<uint64_t> callback_bytes{0u};

    eng::save::ShardedSavePayload payload{};
    payload.shards.resize(1u);
    payload.shards[0].bytes.assign(
        reinterpret_cast<const uint8_t*>(kExpected),
        reinterpret_cast<const uint8_t*>(kExpected) + kExpectedLen);
    payload.shards[0].start_index = 0u;
    payload.shards[0].end_index   = 1u;

    eng::save::SaveCommitRequest req{};
    req.target_path = target_path;
    req.payload     = std::move(payload);
    req.mode        = eng::save::SaveCommitMode::AsyncBackground;
    req.transform_fn = [](const eng::save::ShardedSavePayload& p, std::vector<uint8_t>& out) {
        Sleep(25u); // Ensure job is still queued/in-flight when FlushSaveSpoolBarrier() enters
        out = p.shards[0].bytes;
        return true;
    };
    g_pending_commits.fetch_add(1u, std::memory_order_acq_rel);
    req.on_complete = [&](bool ok, uint64_t bytes) {
        callback_ok.store(ok, std::memory_order_release);
        callback_bytes.store(bytes, std::memory_order_release);
        g_pending_commits.fetch_sub(1u, std::memory_order_release);
    };

    if (!g_spool.submit(std::move(req))) {
        DeleteFileW(target_path.c_str());
        return false;
    }

    FlushSaveSpoolBarrier();

    const bool pending_zero = (g_pending_commits.load(std::memory_order_acquire) == 0u);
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
    DeleteFileW(target_path.c_str());

    return pending_zero &&
           callback_ok.load(std::memory_order_acquire) &&
           callback_bytes.load(std::memory_order_acquire) == kExpectedLen &&
           stats_after.commits_completed >= stats_before.commits_completed + 1u &&
           stats_after.barrier_flushes >= stats_before.barrier_flushes + 1u &&
           file_ok;
}

} // namespace hoi4_save
