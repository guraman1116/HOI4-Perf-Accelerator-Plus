#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstddef>

namespace hoi4_launch {

struct LaunchConfig {
    static constexpr size_t kModeCap    = 32;
    static constexpr size_t kPathCap    = 1024;
    static constexpr size_t kProfileCap = 128;

    wchar_t mode[kModeCap]{};
    wchar_t config_path[kPathCap]{};
    wchar_t log_dir[kPathCap]{};
    wchar_t profile_name[kProfileCap]{};
    bool    is_clean = false;
};

namespace detail {

inline bool IsAsciiSpace(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

inline bool IsWideSpace(wchar_t c) noexcept {
    return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n';
}

inline char ToAsciiLower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

inline void TrimAsciiSlice(const char*& p, size_t& len) noexcept {
    while (len > 0 && IsAsciiSpace(*p)) {
        ++p;
        --len;
    }
    while (len > 0 && IsAsciiSpace(p[len - 1])) {
        --len;
    }
}

inline size_t AsciiStrLen(const char* s) noexcept {
    if (!s) return 0;
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}

inline size_t WideStrLen(const wchar_t* s) noexcept {
    if (!s) return 0;
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}

inline const char* FindAsciiChar(const char* p, char ch, size_t len) noexcept {
    for (size_t i = 0; i < len; ++i) {
        if (p[i] == ch) return p + i;
    }
    return nullptr;
}

inline wchar_t ToAsciiLowerW(wchar_t c) noexcept {
    return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + (L'a' - L'A')) : c;
}

inline bool WideIEquals(const wchar_t* a, const wchar_t* b) noexcept {
    if (!a || !b) return a == b;
    while (*a && *b) {
        if (ToAsciiLowerW(*a) != ToAsciiLowerW(*b)) return false;
        ++a;
        ++b;
    }
    return *a == *b;
}

inline bool AsciiIEquals(const char* p, size_t len, const char* lit) noexcept {
    const size_t lit_len = AsciiStrLen(lit);
    if (len != lit_len) return false;
    for (size_t i = 0; i < len; ++i) {
        if (ToAsciiLower(p[i]) != ToAsciiLower(lit[i])) return false;
    }
    return true;
}

inline void CopyWideTrunc(wchar_t* dst, size_t dst_cap, const wchar_t* src, size_t src_len) noexcept {
    if (!dst || dst_cap == 0) return;
    if (!src || src_len == 0) {
        dst[0] = L'\0';
        return;
    }
    const size_t n = (src_len < (dst_cap - 1)) ? src_len : (dst_cap - 1);
    for (size_t i = 0; i < n; ++i) {
        dst[i] = src[i];
    }
    dst[n] = L'\0';
}

inline void SetWideLiteral(wchar_t* dst, size_t dst_cap, const wchar_t* lit) noexcept {
    if (!dst || dst_cap == 0) return;
    CopyWideTrunc(dst, dst_cap, lit, lit ? WideStrLen(lit) : 0);
}

inline void Utf8SliceToWide(const char* src, size_t src_len, wchar_t* dst, size_t dst_cap) noexcept {
    if (!dst || dst_cap == 0) return;
    dst[0] = L'\0';
    if (!src || src_len == 0) return;

    const int in_len = static_cast<int>(src_len);
    const int out_max = static_cast<int>(dst_cap - 1);
    int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, src, in_len, dst, out_max);
    if (written <= 0) {
        written = MultiByteToWideChar(CP_ACP, 0, src, in_len, dst, out_max);
    }
    if (written > 0 && static_cast<size_t>(written) < dst_cap) {
        dst[written] = L'\0';
    } else {
        dst[0] = L'\0';
    }
}

inline bool ReadEnvTrimmedW(const wchar_t* env_name, wchar_t* dst, size_t dst_cap) noexcept {
    if (!env_name || !dst || dst_cap == 0) return false;

    auto* raw = static_cast<wchar_t*>(HeapAlloc(GetProcessHeap(), 0, LaunchConfig::kPathCap * sizeof(wchar_t)));
    if (!raw) return false;
    const DWORD n = GetEnvironmentVariableW(env_name, raw, static_cast<DWORD>(LaunchConfig::kPathCap));
    if (n == 0 || n >= LaunchConfig::kPathCap) {
        HeapFree(GetProcessHeap(), 0, raw);
        return false;
    }

    const wchar_t* p = raw;
    size_t len = static_cast<size_t>(n);
    while (len > 0 && IsWideSpace(*p)) {
        ++p;
        --len;
    }
    while (len > 0 && IsWideSpace(p[len - 1])) {
        --len;
    }
    if (len >= 2 && p[0] == L'"' && p[len - 1] == L'"') {
        ++p;
        len -= 2;
    }
    if (len == 0) {
        HeapFree(GetProcessHeap(), 0, raw);
        return false;
    }

    CopyWideTrunc(dst, dst_cap, p, len);
    HeapFree(GetProcessHeap(), 0, raw);
    return true;
}

inline void ApplyDefaults(LaunchConfig& cfg) noexcept {
    SetWideLiteral(cfg.mode, LaunchConfig::kModeCap, L"accel");
    cfg.config_path[0] = L'\0';
    cfg.log_dir[0]     = L'\0';
    SetWideLiteral(cfg.profile_name, LaunchConfig::kProfileCap, L"default");
    cfg.is_clean = false;
}

inline void FinalizeConfig(LaunchConfig& cfg) noexcept {
    if (cfg.mode[0] == L'\0') {
        SetWideLiteral(cfg.mode, LaunchConfig::kModeCap, L"accel");
    }
    if (cfg.profile_name[0] == L'\0') {
        SetWideLiteral(cfg.profile_name, LaunchConfig::kProfileCap, L"default");
    }
    cfg.is_clean = WideIEquals(cfg.mode, L"clean");
}

} // namespace detail

// Parses UTF-8 launch_state.ini contents in-memory (zero heap allocations, DllMain-safe).
inline void ParseLaunchStateBuffer(const char* data, size_t data_len, LaunchConfig& cfg) noexcept {
    if (!data || data_len == 0) return;

    size_t pos = 0;
    // Strip optional UTF-8 BOM
    if (data_len >= 3 &&
        static_cast<unsigned char>(data[0]) == 0xEFu &&
        static_cast<unsigned char>(data[1]) == 0xBBu &&
        static_cast<unsigned char>(data[2]) == 0xBFu) {
        pos = 3;
    }

    bool in_launch_section = false;
    while (pos < data_len) {
        const size_t line_start = pos;
        while (pos < data_len && data[pos] != '\n') {
            ++pos;
        }
        size_t line_len = pos - line_start;
        if (pos < data_len && data[pos] == '\n') {
            ++pos;
        }

        const char* line = data + line_start;
        detail::TrimAsciiSlice(line, line_len);
        if (line_len == 0) continue;
        if (line[0] == ';' || line[0] == '#') continue;

        if (line[0] == '[') {
            const char* close = detail::FindAsciiChar(line + 1, ']', line_len - 1);
            if (close) {
                const char* sec = line + 1;
                size_t sec_len = static_cast<size_t>(close - sec);
                detail::TrimAsciiSlice(sec, sec_len);
                in_launch_section = detail::AsciiIEquals(sec, sec_len, "launch");
            }
            continue;
        }

        if (!in_launch_section) continue;

        const char* eq = detail::FindAsciiChar(line, '=', line_len);
        if (!eq) continue;

        const char* key = line;
        size_t key_len = static_cast<size_t>(eq - line);
        detail::TrimAsciiSlice(key, key_len);

        const char* val = eq + 1;
        size_t val_len = static_cast<size_t>((line + line_len) - val);
        detail::TrimAsciiSlice(val, val_len);

        if (val_len >= 2 && val[0] == '"' && val[val_len - 1] == '"') {
            ++val;
            val_len -= 2;
        }

        if (detail::AsciiIEquals(key, key_len, "mode")) {
            if (val_len > 0) {
                detail::Utf8SliceToWide(val, val_len, cfg.mode, LaunchConfig::kModeCap);
            }
        } else if (detail::AsciiIEquals(key, key_len, "config_path")) {
            detail::Utf8SliceToWide(val, val_len, cfg.config_path, LaunchConfig::kPathCap);
        } else if (detail::AsciiIEquals(key, key_len, "log_dir")) {
            detail::Utf8SliceToWide(val, val_len, cfg.log_dir, LaunchConfig::kPathCap);
        } else if (detail::AsciiIEquals(key, key_len, "profile_name")) {
            if (val_len > 0) {
                detail::Utf8SliceToWide(val, val_len, cfg.profile_name, LaunchConfig::kProfileCap);
            }
        }
    }
}

// Loads a launch_state.ini file via CreateFileW + ReadFile into a fixed stack buffer (DllMain-safe).
inline bool ReadLaunchStateFile(const wchar_t* ini_path, LaunchConfig& cfg) noexcept {
    if (!ini_path || !ini_path[0]) return false;

    HANDLE hFile = CreateFileW(
        ini_path,
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    constexpr size_t kBufCap = 8192;
    auto* buf = static_cast<char*>(HeapAlloc(GetProcessHeap(), 0, kBufCap));
    if (!buf) {
        CloseHandle(hFile);
        return false;
    }
    size_t total_read = 0;
    while (total_read < kBufCap) {
        DWORD chunk = 0;
        const DWORD to_read = static_cast<DWORD>(kBufCap - total_read);
        if (!ReadFile(hFile, buf + total_read, to_read, &chunk, nullptr) || chunk == 0) {
            break;
        }
        total_read += static_cast<size_t>(chunk);
    }
    CloseHandle(hFile);

    if (total_read > 0) {
        ParseLaunchStateBuffer(buf, total_read, cfg);
    }
    HeapFree(GetProcessHeap(), 0, buf);
    return true;
}

// Applies HOI4_MP_* process environment variables (highest priority).
inline void ApplyLaunchEnvOverrides(LaunchConfig& cfg) noexcept {
    auto* tmp = static_cast<wchar_t*>(HeapAlloc(GetProcessHeap(), 0, LaunchConfig::kPathCap * sizeof(wchar_t)));
    if (!tmp) return;
    if (detail::ReadEnvTrimmedW(L"HOI4_MP_MODE", tmp, LaunchConfig::kModeCap)) {
        detail::SetWideLiteral(cfg.mode, LaunchConfig::kModeCap, tmp);
    }
    if (detail::ReadEnvTrimmedW(L"HOI4_MP_CONFIG_PATH", tmp, LaunchConfig::kPathCap)) {
        detail::SetWideLiteral(cfg.config_path, LaunchConfig::kPathCap, tmp);
    }
    if (detail::ReadEnvTrimmedW(L"HOI4_MP_LOG_DIR", tmp, LaunchConfig::kPathCap)) {
        detail::SetWideLiteral(cfg.log_dir, LaunchConfig::kPathCap, tmp);
    }
    if (detail::ReadEnvTrimmedW(L"HOI4_MP_PROFILE_NAME", tmp, LaunchConfig::kProfileCap)) {
        detail::SetWideLiteral(cfg.profile_name, LaunchConfig::kProfileCap, tmp);
    }
    HeapFree(GetProcessHeap(), 0, tmp);
}

// Resolves launch configuration from:
//   1. Process env vars: HOI4_MP_MODE, HOI4_MP_CONFIG_PATH, HOI4_MP_LOG_DIR, HOI4_MP_PROFILE_NAME
//   2. <plugins_dir>\launch_state.ini ([launch] section)
//   3. Defaults: mode="accel", config_path="", log_dir="", profile_name="default"
inline void ResolveLaunchConfig(const wchar_t* plugins_dir, LaunchConfig& out) noexcept {
    detail::ApplyDefaults(out);

    if (plugins_dir && plugins_dir[0]) {
        const size_t dir_len = detail::WideStrLen(plugins_dir);
        const bool has_sep = (plugins_dir[dir_len - 1] == L'\\' || plugins_dir[dir_len - 1] == L'/');
        static constexpr wchar_t kIniName[] = L"launch_state.ini";
        const size_t name_len = (sizeof(kIniName) / sizeof(kIniName[0])) - 1;
        auto* ini_path = static_cast<wchar_t*>(HeapAlloc(GetProcessHeap(), 0, LaunchConfig::kPathCap * sizeof(wchar_t)));
        size_t pos = 0;
        if (ini_path && dir_len + (has_sep ? 0 : 1) + name_len + 1 <= LaunchConfig::kPathCap) {
            for (size_t i = 0; i < dir_len; ++i) ini_path[pos++] = plugins_dir[i];
            if (!has_sep) ini_path[pos++] = L'\\';
            for (size_t i = 0; i < name_len; ++i) ini_path[pos++] = kIniName[i];
            ini_path[pos] = L'\0';
            ReadLaunchStateFile(ini_path, out);
        }
        if (ini_path) {
            HeapFree(GetProcessHeap(), 0, ini_path);
        }
    }

    ApplyLaunchEnvOverrides(out);
    detail::FinalizeConfig(out);
}

} // namespace hoi4_launch
