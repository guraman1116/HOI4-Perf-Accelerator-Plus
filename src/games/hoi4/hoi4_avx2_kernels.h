#pragma once
#include <cstddef>
#include <cstdint>

namespace hoi4_avx2 {

struct FrustumPlanesScalar {
    float nx[4];
    float ny_py[4]; // ny * ((ny > 0.0f) ? 0.0f : 70.0f)
    float nz[4];
    float d[4];
};

// Initializes runtime CPUID + OSXSAVE + XCR0(YMM) AVX2 dispatch table.
// Safe to call multiple times; returns true iff full AVX2+BMI1+BMI2 is active.
bool InitAvx2Dispatch() noexcept;

// True iff InitAvx2Dispatch() verified AVX2 support on this CPU.
bool IsAvx2Active() noexcept;

// ============================================================================
// Baseline SSE2 / Scalar reference implementations (always safe on any x64 CPU)
// ============================================================================
uint8_t  FrustumCull8Boxes_Sse2(const FrustumPlanesScalar& pl,
                                const int32_t min_x[8],
                                const int32_t max_x[8],
                                const int32_t min_z[8],
                                const int32_t max_z[8]) noexcept;

int32_t  FindModEntrySmall_Sse2(const void* entries_16b, int32_t count, uint32_t id) noexcept;
uint64_t Pack64Int64Pos_Sse2(const int64_t* p) noexcept;
int32_t  FindInt32_Sse2(const int32_t* arr, int32_t count, int32_t target) noexcept;
int __fastcall Memcmp_Sse2(const void* a_raw, const void* b_raw, size_t n) noexcept;
bool     Pair16AllZeroSecond_Sse2(const uint8_t* data, int32_t count) noexcept;
uint8_t  FindSupplyMotorMode_Sse2(const uint8_t* data, int32_t count, uint32_t key, uint8_t default_mode) noexcept;

// ============================================================================
// AVX2 implementations (compiled with /arch:AVX2 in hoi4_avx2_kernels.cpp ONLY;
// NEVER call directly without checking IsAvx2Active() / eng::cpu::HasFullAvx2()!)
// ============================================================================
uint8_t  FrustumCull8Boxes_Avx2(const FrustumPlanesScalar& pl,
                                const int32_t min_x[8],
                                const int32_t max_x[8],
                                const int32_t min_z[8],
                                const int32_t max_z[8]) noexcept;

int32_t  FindModEntrySmall_Avx2(const void* entries_16b, int32_t count, uint32_t id) noexcept;
uint64_t Pack64Int64Pos_Avx2(const int64_t* p) noexcept;
int32_t  FindInt32_Avx2(const int32_t* arr, int32_t count, int32_t target) noexcept;
int __fastcall Memcmp_Avx2(const void* a_raw, const void* b_raw, size_t n) noexcept;
bool     Pair16AllZeroSecond_Avx2(const uint8_t* data, int32_t count) noexcept;
uint8_t  FindSupplyMotorMode_Avx2(const uint8_t* data, int32_t count, uint32_t key, uint8_t default_mode) noexcept;

// ============================================================================
// Runtime-dispatched function pointer table (initialized by InitAvx2Dispatch)
// ============================================================================
struct DispatchTable {
    uint8_t  (*frustum_cull_8)(const FrustumPlanesScalar&, const int32_t[8], const int32_t[8], const int32_t[8], const int32_t[8]) noexcept;
    int32_t  (*find_mod_small)(const void*, int32_t, uint32_t) noexcept;
    uint64_t (*pack64_i64_pos)(const int64_t*) noexcept;
    int32_t  (*find_int32)(const int32_t*, int32_t, int32_t) noexcept;
    int (__fastcall* memcmp_fn)(const void*, const void*, size_t) noexcept;
    bool     (*pair16_all_zero)(const uint8_t*, int32_t) noexcept;
    uint8_t  (*find_supply_motor)(const uint8_t*, int32_t, uint32_t, uint8_t) noexcept;
};

extern DispatchTable g_dispatch;

} // namespace hoi4_avx2
