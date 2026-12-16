#if defined(__AVX__) || defined(__AVX2__)
#error "hoi4_avx2_dispatch.cpp MUST be compiled as baseline x86-64 (NO /arch:AVX or /arch:AVX2)"
#endif

#include "hoi4_avx2_kernels.h"
#include "cpu_features.h"
#include <emmintrin.h>
#include <intrin.h>
#include <atomic>
#include <cstring>

namespace hoi4_avx2 {

namespace {

std::atomic<bool> g_avx2_active{false};

__forceinline int CmpByteU8(uint8_t a, uint8_t b) noexcept {
    return (a < b) ? -1 : 1;
}

__forceinline int CmpVec16Mismatch(const uint8_t* a, const uint8_t* b, uint32_t eq_mask) noexcept {
    unsigned long idx = 0u;
    _BitScanForward(&idx, static_cast<unsigned long>(eq_mask ^ 0xFFFFu));
    return CmpByteU8(a[idx], b[idx]);
}

__forceinline uint32_t Pack4Int64Pos_Sse2Impl(const int64_t* p, const __m128i zero) noexcept {
    const __m128i a      = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
    const __m128i b      = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 2));
    const __m128i los    = _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(a), _mm_castsi128_ps(b), _MM_SHUFFLE(2, 0, 2, 0)));
    const __m128i his    = _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(a), _mm_castsi128_ps(b), _MM_SHUFFLE(3, 1, 3, 1)));
    const __m128i gt_hi  = _mm_cmpgt_epi32(his, zero);
    const __m128i eq_hi  = _mm_cmpeq_epi32(his, zero);
    const __m128i eq_lo  = _mm_cmpeq_epi32(los, zero);
    const __m128i pos_lo = _mm_andnot_si128(eq_lo, eq_hi);
    const __m128i pos    = _mm_or_si128(gt_hi, pos_lo);
    return static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(pos)));
}

} // namespace

uint8_t FrustumCull8Boxes_Sse2(const FrustumPlanesScalar& pl,
                               const int32_t min_x[8],
                               const int32_t max_x[8],
                               const int32_t min_z[8],
                               const int32_t max_z[8]) noexcept {
    const __m128 zero    = _mm_setzero_ps();
    const __m128 nx4     = _mm_loadu_ps(pl.nx);
    const __m128 ny_py4  = _mm_loadu_ps(pl.ny_py);
    const __m128 nz4     = _mm_loadu_ps(pl.nz);
    const __m128 d4      = _mm_loadu_ps(pl.d);
    const __m128 mx_mask = _mm_cmpgt_ps(nx4, zero);
    const __m128 mz_mask = _mm_cmpgt_ps(nz4, zero);

    uint8_t vis_mask = 0u;
    for (int i = 0; i < 8; ++i) {
        const __m128 box_f  = _mm_cvtepi32_ps(_mm_set_epi32(max_z[i], min_z[i], max_x[i], min_x[i]));
        const __m128 min_x4 = _mm_shuffle_ps(box_f, box_f, _MM_SHUFFLE(0, 0, 0, 0));
        const __m128 max_x4 = _mm_shuffle_ps(box_f, box_f, _MM_SHUFFLE(1, 1, 1, 1));
        const __m128 min_z4 = _mm_shuffle_ps(box_f, box_f, _MM_SHUFFLE(2, 2, 2, 2));
        const __m128 max_z4 = _mm_shuffle_ps(box_f, box_f, _MM_SHUFFLE(3, 3, 3, 3));

        const __m128 px4  = _mm_or_ps(_mm_and_ps(mx_mask, min_x4), _mm_andnot_ps(mx_mask, max_x4));
        const __m128 pz4  = _mm_or_ps(_mm_and_ps(mz_mask, min_z4), _mm_andnot_ps(mz_mask, max_z4));
        const __m128 dot4 = _mm_add_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(px4, nx4), ny_py4),
                                                  _mm_mul_ps(pz4, nz4)),
                                       d4);
        if (_mm_movemask_ps(_mm_cmpgt_ps(dot4, zero)) == 0) {
            vis_mask |= static_cast<uint8_t>(1u << i);
        }
    }
    return vis_mask;
}

int32_t FindModEntrySmall_Sse2(const void* entries_16b, int32_t count, uint32_t id) noexcept {
    const auto* p = reinterpret_cast<const uint8_t*>(entries_16b);
    const __m128i v_id = _mm_set1_epi32(static_cast<int32_t>(id));
    int32_t i = 0;
    while (i + 4 <= count) {
        const __m128i e0   = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + static_cast<size_t>(i + 0) * 16u));
        const __m128i e1   = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + static_cast<size_t>(i + 1) * 16u));
        const __m128i e2   = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + static_cast<size_t>(i + 2) * 16u));
        const __m128i e3   = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + static_cast<size_t>(i + 3) * 16u));
        const __m128i id01 = _mm_unpacklo_epi32(e0, e1);
        const __m128i id23 = _mm_unpacklo_epi32(e2, e3);
        const __m128i ids  = _mm_unpacklo_epi64(id01, id23);
        const int mask     = _mm_movemask_epi8(_mm_cmpeq_epi32(ids, v_id));
        if (mask != 0) {
            unsigned long bit_pos = 0u;
            _BitScanForward(&bit_pos, static_cast<unsigned long>(mask));
            return i + static_cast<int32_t>(bit_pos >> 2u);
        }
        i += 4;
    }
    for (; i < count; ++i) {
        uint32_t entry_id = 0u;
        std::memcpy(&entry_id, p + static_cast<size_t>(i) * 16u, sizeof(uint32_t));
        if (entry_id == id) return i;
    }
    return -1;
}

uint64_t Pack64Int64Pos_Sse2(const int64_t* p) noexcept {
    const __m128i zero = _mm_setzero_si128();
    uint64_t word = 0ULL;
    for (uint32_t k = 0u; k < 16u; ++k) {
        word |= static_cast<uint64_t>(Pack4Int64Pos_Sse2Impl(p + static_cast<size_t>(k) * 4u, zero)) << (k * 4u);
    }
    return word;
}

int32_t FindInt32_Sse2(const int32_t* arr, int32_t count, int32_t target) noexcept {
    const __m128i v_tgt = _mm_set1_epi32(target);
    int32_t i = 0;
    while (i + 4 <= count) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(arr + i));
        const int m = _mm_movemask_epi8(_mm_cmpeq_epi32(v, v_tgt));
        if (m != 0) {
            unsigned long bit = 0u;
            _BitScanForward(&bit, static_cast<unsigned long>(m));
            return i + static_cast<int32_t>(bit >> 2u);
        }
        i += 4;
    }
    for (; i < count; ++i) {
        if (arr[i] == target) return i;
    }
    return -1;
}

int __fastcall Memcmp_Sse2(const void* a_raw, const void* b_raw, size_t n) noexcept {
    const auto* a = reinterpret_cast<const uint8_t*>(a_raw);
    const auto* b = reinterpret_cast<const uint8_t*>(b_raw);
    if (n >= 16u) {
        const __m128i va = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a));
        const __m128i vb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b));
        const uint32_t m = static_cast<uint32_t>(_mm_movemask_epi8(_mm_cmpeq_epi8(va, vb)));
        if (m != 0xFFFFu) return CmpVec16Mismatch(a, b, m);
        if (n == 16u) return 0;

        const uint8_t* const a_end = a + n;
        const uint8_t* const b_end = b + n;
        a += 16u;
        b += 16u;
        size_t rem = n - 16u;
        while (rem >= 16u) {
            const __m128i va2 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a));
            const __m128i vb2 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b));
            const uint32_t m2 = static_cast<uint32_t>(_mm_movemask_epi8(_mm_cmpeq_epi8(va2, vb2)));
            if (m2 != 0xFFFFu) return CmpVec16Mismatch(a, b, m2);
            a += 16u;
            b += 16u;
            rem -= 16u;
        }
        if (rem != 0u) {
            const uint8_t* const at = a_end - 16u;
            const uint8_t* const bt = b_end - 16u;
            const __m128i vat = _mm_loadu_si128(reinterpret_cast<const __m128i*>(at));
            const __m128i vbt = _mm_loadu_si128(reinterpret_cast<const __m128i*>(bt));
            const uint32_t mt = static_cast<uint32_t>(_mm_movemask_epi8(_mm_cmpeq_epi8(vat, vbt)));
            if (mt != 0xFFFFu) return CmpVec16Mismatch(at, bt, mt);
        }
        return 0;
    }
    for (size_t i = 0u; i < n; ++i) {
        if (a[i] != b[i]) return CmpByteU8(a[i], b[i]);
    }
    return 0;
}

bool Pair16AllZeroSecond_Sse2(const uint8_t* data, int32_t count) noexcept {
    const __m128i zero = _mm_setzero_si128();
    int32_t i = 0;
    while (i + 2 <= count) {
        const __m128i v0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + static_cast<size_t>(i) * 16u));
        const __m128i v1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + static_cast<size_t>(i + 1) * 16u));
        const __m128i hi = _mm_unpackhi_epi64(v0, v1);
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(hi, zero)) != 0xFFFF) {
            return false;
        }
        i += 2;
    }
    for (; i < count; ++i) {
        int64_t val = 0;
        std::memcpy(&val, data + static_cast<size_t>(i) * 16u + 8u, sizeof(int64_t));
        if (val != 0LL) return false;
    }
    return true;
}

uint8_t FindSupplyMotorMode_Sse2(const uint8_t* data, int32_t count, uint32_t key, uint8_t default_mode) noexcept {
    if (count <= 0 || !data) return default_mode;
    const uint8_t* p = data;
    const uint8_t* const end = data + static_cast<size_t>(count) * 8u;
    const __m128i vkey = _mm_set1_epi32(static_cast<int32_t>(key));
    while (p + 32u <= end) {
        const __m128i v0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
        const __m128i v1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 16u));
        const int m0 = _mm_movemask_epi8(_mm_cmpeq_epi32(v0, vkey)) & 0x0F0F;
        if (m0) return p[(m0 & 0x000F) ? 4u : 12u];
        const int m1 = _mm_movemask_epi8(_mm_cmpeq_epi32(v1, vkey)) & 0x0F0F;
        if (m1) return p[(m1 & 0x000F) ? 20u : 28u];
        p += 32u;
    }
    while (p < end) {
        uint32_t k = 0u;
        std::memcpy(&k, p, sizeof(uint32_t));
        if (k == key) return p[4];
        p += 8u;
    }
    return default_mode;
}

DispatchTable g_dispatch{
    &FrustumCull8Boxes_Sse2,
    &FindModEntrySmall_Sse2,
    &Pack64Int64Pos_Sse2,
    &FindInt32_Sse2,
    &Memcmp_Sse2,
    &Pair16AllZeroSecond_Sse2,
    &FindSupplyMotorMode_Sse2,
};

bool InitAvx2Dispatch() noexcept {
    const bool has_avx2 = eng::cpu::HasFullAvx2();
    if (has_avx2) {
        g_dispatch.frustum_cull_8    = &FrustumCull8Boxes_Avx2;
        g_dispatch.find_mod_small    = &FindModEntrySmall_Avx2;
        g_dispatch.pack64_i64_pos    = &Pack64Int64Pos_Avx2;
        g_dispatch.find_int32        = &FindInt32_Avx2;
        g_dispatch.memcmp_fn         = &Memcmp_Avx2;
        g_dispatch.pair16_all_zero   = &Pair16AllZeroSecond_Avx2;
        g_dispatch.find_supply_motor = &FindSupplyMotorMode_Avx2;
        g_avx2_active.store(true, std::memory_order_release);
    } else {
        g_dispatch.frustum_cull_8    = &FrustumCull8Boxes_Sse2;
        g_dispatch.find_mod_small    = &FindModEntrySmall_Sse2;
        g_dispatch.pack64_i64_pos    = &Pack64Int64Pos_Sse2;
        g_dispatch.find_int32        = &FindInt32_Sse2;
        g_dispatch.memcmp_fn         = &Memcmp_Sse2;
        g_dispatch.pair16_all_zero   = &Pair16AllZeroSecond_Sse2;
        g_dispatch.find_supply_motor = &FindSupplyMotorMode_Sse2;
        g_avx2_active.store(false, std::memory_order_release);
    }
    return has_avx2;
}

bool IsAvx2Active() noexcept {
    return g_avx2_active.load(std::memory_order_acquire);
}

} // namespace hoi4_avx2
