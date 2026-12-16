// ============================================================================
// Runtime-Dispatched AVX2 Kernels (compiled with per-file /arch:AVX2 ONLY)
//
// Safety invariants:
//   1. Every non-stack memory load/store uses unaligned intrinsics
//      (_mm256_loadu_* / _mm256_storeu_*) -> 0 aligned-SIMD #GP faults.
//   2. Compiled with /fp:precise and NO FMA fusion -> 0-ULP Bit-Exact parity
//      with the baseline SSE2 implementations.
//   3. NEVER called directly unless eng::cpu::HasFullAvx2() returned true.
// ============================================================================
#include "hoi4_avx2_kernels.h"
#include <immintrin.h>
#include <intrin.h>
#include <cstring>

namespace hoi4_avx2 {

namespace {

__forceinline int CmpByteU8(uint8_t a, uint8_t b) noexcept {
    return (a < b) ? -1 : 1;
}

__forceinline int CmpVec32Mismatch(const uint8_t* a, const uint8_t* b, uint32_t eq_mask) noexcept {
    unsigned long idx = 0u;
    _BitScanForward(&idx, static_cast<unsigned long>(~eq_mask));
    return CmpByteU8(a[idx], b[idx]);
}

__forceinline int CmpVec16Mismatch(const uint8_t* a, const uint8_t* b, uint32_t eq_mask) noexcept {
    unsigned long idx = 0u;
    _BitScanForward(&idx, static_cast<unsigned long>(eq_mask ^ 0xFFFFu));
    return CmpByteU8(a[idx], b[idx]);
}

} // namespace

// ----------------------------------------------------------------------------
// 1. 8-wide AVX2 Frustum Cull (1-cam hot path in MapGraph::FrustumCullRange)
//    Exact IEEE-754 operation order: (((px * nx) + ny_py) + (pz * nz)) + d > 0
// ----------------------------------------------------------------------------
uint8_t FrustumCull8Boxes_Avx2(const FrustumPlanesScalar& pl,
                               const int32_t min_x[8],
                               const int32_t max_x[8],
                               const int32_t min_z[8],
                               const int32_t max_z[8]) noexcept {
    const __m256 vmin_x = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(min_x)));
    const __m256 vmax_x = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(max_x)));
    const __m256 vmin_z = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(min_z)));
    const __m256 vmax_z = _mm256_cvtepi32_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(max_z)));
    const __m256 zero   = _mm256_setzero_ps();

    uint32_t culled_mask = 0u;
    for (int p = 0; p < 4; ++p) {
        const __m256 px    = (pl.nx[p] > 0.0f) ? vmin_x : vmax_x;
        const __m256 pz    = (pl.nz[p] > 0.0f) ? vmin_z : vmax_z;
        const __m256 nx8   = _mm256_set1_ps(pl.nx[p]);
        const __m256 nypy8 = _mm256_set1_ps(pl.ny_py[p]);
        const __m256 nz8   = _mm256_set1_ps(pl.nz[p]);
        const __m256 d8    = _mm256_set1_ps(pl.d[p]);

        const __m256 t0   = _mm256_mul_ps(px, nx8);
        const __m256 t1   = _mm256_add_ps(t0, nypy8);
        const __m256 t2   = _mm256_mul_ps(pz, nz8);
        const __m256 t3   = _mm256_add_ps(t1, t2);
        const __m256 dot8 = _mm256_add_ps(t3, d8);

        culled_mask |= static_cast<uint32_t>(_mm256_movemask_ps(_mm256_cmp_ps(dot8, zero, _CMP_GT_OQ)));
        if (culled_mask == 0xFFu) {
            return 0u;
        }
    }
    return static_cast<uint8_t>((~culled_mask) & 0xFFu);
}

// ----------------------------------------------------------------------------
// 2. 8-wide AVX2 CModifier small-array ID scan (16B stride: {u32 id, u32 pad, i64 val})
// ----------------------------------------------------------------------------
int32_t FindModEntrySmall_Avx2(const void* entries_16b, int32_t count, uint32_t id) noexcept {
    const auto* p = reinterpret_cast<const uint8_t*>(entries_16b);
    const __m256i v_id   = _mm256_set1_epi32(static_cast<int32_t>(id));
    const __m256i v_perm = _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7);

    int32_t i = 0;
    while (i + 8 <= count) {
        const __m256 f0 = _mm256_loadu_ps(reinterpret_cast<const float*>(p + static_cast<size_t>(i) * 16u + 0u));
        const __m256 f1 = _mm256_loadu_ps(reinterpret_cast<const float*>(p + static_cast<size_t>(i) * 16u + 32u));
        const __m256 f2 = _mm256_loadu_ps(reinterpret_cast<const float*>(p + static_cast<size_t>(i) * 16u + 64u));
        const __m256 f3 = _mm256_loadu_ps(reinterpret_cast<const float*>(p + static_cast<size_t>(i) * 16u + 96u));

        // Gather dword[0] (lane0) and dword[4] (lane1) of each 32B vector:
        // a = [id0, id0, id2, id2 | id1, id1, id3, id3]
        // b = [id4, id4, id6, id6 | id5, id5, id7, id7]
        const __m256 a = _mm256_shuffle_ps(f0, f1, _MM_SHUFFLE(0, 0, 0, 0));
        const __m256 b = _mm256_shuffle_ps(f2, f3, _MM_SHUFFLE(0, 0, 0, 0));
        // c = [id0, id2, id4, id6 | id1, id3, id5, id7]
        const __m256i c   = _mm256_castps_si256(_mm256_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0)));
        // ids = [id0, id1, id2, id3, id4, id5, id6, id7]
        const __m256i ids = _mm256_permutevar8x32_epi32(c, v_perm);

        const uint32_t mask = static_cast<uint32_t>(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(ids, v_id))));
        if (mask != 0u) {
            unsigned long bit_pos = 0u;
            _BitScanForward(&bit_pos, static_cast<unsigned long>(mask));
            return i + static_cast<int32_t>(bit_pos);
        }
        i += 8;
    }

    if (i + 4 <= count) {
        const __m256 f0 = _mm256_loadu_ps(reinterpret_cast<const float*>(p + static_cast<size_t>(i) * 16u + 0u));
        const __m256 f1 = _mm256_loadu_ps(reinterpret_cast<const float*>(p + static_cast<size_t>(i) * 16u + 32u));
        const __m256 a  = _mm256_shuffle_ps(f0, f1, _MM_SHUFFLE(0, 0, 0, 0));
        // a = [id0, id0, id2, id2 | id1, id1, id3, id3]
        const __m256i ids4 = _mm256_permutevar8x32_epi32(_mm256_castps_si256(a),
                                                        _mm256_setr_epi32(0, 4, 2, 6, 0, 0, 0, 0));
        const uint32_t mask = static_cast<uint32_t>(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(ids4, v_id)))) & 0x0Fu;
        if (mask != 0u) {
            unsigned long bit_pos = 0u;
            _BitScanForward(&bit_pos, static_cast<unsigned long>(mask));
            return i + static_cast<int32_t>(bit_pos);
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

// ----------------------------------------------------------------------------
// 3. AVX2 64-element int64_t > 0 BitMatrix row packer
// ----------------------------------------------------------------------------
uint64_t Pack64Int64Pos_Avx2(const int64_t* p) noexcept {
    const __m256i zero = _mm256_setzero_si256();
    uint64_t word = 0ULL;
    for (uint32_t k = 0u; k < 16u; ++k) {
        const __m256i v   = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + static_cast<size_t>(k) * 4u));
        const __m256i gt  = _mm256_cmpgt_epi64(v, zero);
        const uint32_t m4 = static_cast<uint32_t>(_mm256_movemask_pd(_mm256_castsi256_pd(gt)));
        word |= static_cast<uint64_t>(m4) << (k * 4u);
    }
    return word;
}

// ----------------------------------------------------------------------------
// 4. 8-wide AVX2 int32 array search (GameState::FindInt32InArray)
// ----------------------------------------------------------------------------
int32_t FindInt32_Avx2(const int32_t* arr, int32_t count, int32_t target) noexcept {
    const __m256i v_tgt = _mm256_set1_epi32(target);
    int32_t i = 0;
    while (i + 8 <= count) {
        const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(arr + i));
        const uint32_t m = static_cast<uint32_t>(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(v, v_tgt))));
        if (m != 0u) {
            unsigned long bit = 0u;
            _BitScanForward(&bit, static_cast<unsigned long>(m));
            return i + static_cast<int32_t>(bit);
        }
        i += 8;
    }
    for (; i < count; ++i) {
        if (arr[i] == target) return i;
    }
    return -1;
}

// ----------------------------------------------------------------------------
// 5. 32B/iter (128B 4x-unrolled) unaligned AVX2 memcmp (exact -1/0/+1, 0 over-read)
// ----------------------------------------------------------------------------
int __fastcall Memcmp_Avx2(const void* a_raw, const void* b_raw, size_t n) noexcept {
    const auto* a = reinterpret_cast<const uint8_t*>(a_raw);
    const auto* b = reinterpret_cast<const uint8_t*>(b_raw);

    if (n >= 32u) {
        {
            const __m256i va = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a));
            const __m256i vb = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b));
            const uint32_t m = static_cast<uint32_t>(_mm256_movemask_epi8(_mm256_cmpeq_epi8(va, vb)));
            if (m != 0xFFFFFFFFu) {
                return CmpVec32Mismatch(a, b, m);
            }
        }
        if (n == 32u) return 0;

        const uint8_t* const a_end = a + n;
        const uint8_t* const b_end = b + n;
        a += 32u;
        b += 32u;
        size_t rem = n - 32u;

        while (rem >= 128u) {
            const __m256i e0 = _mm256_cmpeq_epi8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(a)),
                                                 _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b)));
            const __m256i e1 = _mm256_cmpeq_epi8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(a + 32u)),
                                                 _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + 32u)));
            const __m256i e2 = _mm256_cmpeq_epi8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(a + 64u)),
                                                 _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + 64u)));
            const __m256i e3 = _mm256_cmpeq_epi8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(a + 96u)),
                                                 _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + 96u)));
            const __m256i all_eq = _mm256_and_si256(_mm256_and_si256(e0, e1), _mm256_and_si256(e2, e3));
            if (static_cast<uint32_t>(_mm256_movemask_epi8(all_eq)) != 0xFFFFFFFFu) {
                uint32_t m = static_cast<uint32_t>(_mm256_movemask_epi8(e0));
                if (m != 0xFFFFFFFFu) return CmpVec32Mismatch(a, b, m);
                m = static_cast<uint32_t>(_mm256_movemask_epi8(e1));
                if (m != 0xFFFFFFFFu) return CmpVec32Mismatch(a + 32u, b + 32u, m);
                m = static_cast<uint32_t>(_mm256_movemask_epi8(e2));
                if (m != 0xFFFFFFFFu) return CmpVec32Mismatch(a + 64u, b + 64u, m);
                m = static_cast<uint32_t>(_mm256_movemask_epi8(e3));
                return CmpVec32Mismatch(a + 96u, b + 96u, m);
            }
            a += 128u;
            b += 128u;
            rem -= 128u;
        }

        while (rem >= 32u) {
            const __m256i va = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a));
            const __m256i vb = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b));
            const uint32_t m = static_cast<uint32_t>(_mm256_movemask_epi8(_mm256_cmpeq_epi8(va, vb)));
            if (m != 0xFFFFFFFFu) {
                return CmpVec32Mismatch(a, b, m);
            }
            a += 32u;
            b += 32u;
            rem -= 32u;
        }

        if (rem != 0u) {
            const uint8_t* const at = a_end - 32u;
            const uint8_t* const bt = b_end - 32u;
            const __m256i va = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(at));
            const __m256i vb = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(bt));
            const uint32_t m = static_cast<uint32_t>(_mm256_movemask_epi8(_mm256_cmpeq_epi8(va, vb)));
            if (m != 0xFFFFFFFFu) {
                return CmpVec32Mismatch(at, bt, m);
            }
        }
        return 0;
    }

    if (n >= 16u) {
        const __m128i va = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a));
        const __m128i vb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b));
        const uint32_t m = static_cast<uint32_t>(_mm_movemask_epi8(_mm_cmpeq_epi8(va, vb)));
        if (m != 0xFFFFu) {
            return CmpVec16Mismatch(a, b, m);
        }
        if (n > 16u) {
            const uint8_t* const at = a + (n - 16u);
            const uint8_t* const bt = b + (n - 16u);
            const __m128i vat = _mm_loadu_si128(reinterpret_cast<const __m128i*>(at));
            const __m128i vbt = _mm_loadu_si128(reinterpret_cast<const __m128i*>(bt));
            const uint32_t mt = static_cast<uint32_t>(_mm_movemask_epi8(_mm_cmpeq_epi8(vat, vbt)));
            if (mt != 0xFFFFu) {
                return CmpVec16Mismatch(at, bt, mt);
            }
        }
        return 0;
    }

    if (n >= 8u) {
        uint64_t xa = 0u, xb = 0u;
        std::memcpy(&xa, a, 8u);
        std::memcpy(&xb, b, 8u);
        if (xa != xb) {
            return (_byteswap_uint64(xa) < _byteswap_uint64(xb)) ? -1 : 1;
        }
        if (n > 8u) {
            std::memcpy(&xa, a + (n - 8u), 8u);
            std::memcpy(&xb, b + (n - 8u), 8u);
            if (xa != xb) {
                return (_byteswap_uint64(xa) < _byteswap_uint64(xb)) ? -1 : 1;
            }
        }
        return 0;
    }

    if (n >= 4u) {
        uint32_t xa = 0u, xb = 0u;
        std::memcpy(&xa, a, 4u);
        std::memcpy(&xb, b, 4u);
        if (xa != xb) {
            return (_byteswap_ulong(xa) < _byteswap_ulong(xb)) ? -1 : 1;
        }
        if (n > 4u) {
            std::memcpy(&xa, a + (n - 4u), 4u);
            std::memcpy(&xb, b + (n - 4u), 4u);
            if (xa != xb) {
                return (_byteswap_ulong(xa) < _byteswap_ulong(xb)) ? -1 : 1;
            }
        }
        return 0;
    }

    for (size_t i = 0u; i < n; ++i) {
        if (a[i] != b[i]) {
            return CmpByteU8(a[i], b[i]);
        }
    }
    return 0;
}

// ----------------------------------------------------------------------------
// 6. AVX2 CEquipmentStockpile::IsAllZero (16B pairs {ptr, i64 amount})
// ----------------------------------------------------------------------------
bool Pair16AllZeroSecond_Avx2(const uint8_t* data, int32_t count) noexcept {
    const __m256i hi64_mask = _mm256_set_epi64x(-1LL, 0LL, -1LL, 0LL);
    int32_t i = 0;
    while (i + 4 <= count) {
        const __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + static_cast<size_t>(i) * 16u));
        const __m256i v1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + static_cast<size_t>(i) * 16u + 32u));
        const __m256i comb = _mm256_or_si256(v0, v1);
        if (!_mm256_testz_si256(comb, hi64_mask)) {
            return false;
        }
        i += 4;
    }
    if (i + 2 <= count) {
        const __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + static_cast<size_t>(i) * 16u));
        if (!_mm256_testz_si256(v0, hi64_mask)) {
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

// ----------------------------------------------------------------------------
// 7. 8-wide AVX2 GetSupplyMotorizationFactor key scan (8B stride: {u32 key, u8 mode, u8[3]})
// ----------------------------------------------------------------------------
uint8_t FindSupplyMotorMode_Avx2(const uint8_t* data, int32_t count, uint32_t key, uint8_t default_mode) noexcept {
    if (count <= 0 || !data) return default_mode;
    const uint8_t* p = data;
    const uint8_t* const end = data + static_cast<size_t>(count) * 8u;
    const __m256i vkey = _mm256_set1_epi32(static_cast<int32_t>(key));

    while (p + 64u <= end) {
        const __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
        const __m256i v1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + 32u));
        const uint32_t m0 = static_cast<uint32_t>(_mm256_movemask_epi8(_mm256_cmpeq_epi32(v0, vkey))) & 0x0F0F0F0Fu;
        if (m0 != 0u) {
            unsigned long byte_pos = 0u;
            _BitScanForward(&byte_pos, static_cast<unsigned long>(m0));
            return p[byte_pos + 4u];
        }
        const uint32_t m1 = static_cast<uint32_t>(_mm256_movemask_epi8(_mm256_cmpeq_epi32(v1, vkey))) & 0x0F0F0F0Fu;
        if (m1 != 0u) {
            unsigned long byte_pos = 0u;
            _BitScanForward(&byte_pos, static_cast<unsigned long>(m1));
            return p[32u + byte_pos + 4u];
        }
        p += 64u;
    }

    if (p + 32u <= end) {
        const __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
        const uint32_t m0 = static_cast<uint32_t>(_mm256_movemask_epi8(_mm256_cmpeq_epi32(v0, vkey))) & 0x0F0F0F0Fu;
        if (m0 != 0u) {
            unsigned long byte_pos = 0u;
            _BitScanForward(&byte_pos, static_cast<unsigned long>(m0));
            return p[byte_pos + 4u];
        }
        p += 32u;
    }

    while (p < end) {
        uint32_t k = 0u;
        std::memcpy(&k, p, sizeof(uint32_t));
        if (k == key) {
            return p[4];
        }
        p += 8u;
    }
    return default_mode;
}

} // namespace hoi4_avx2
