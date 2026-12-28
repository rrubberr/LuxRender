/***************************************************************************
 *   Copyright (C) 1998-2026 by authors (see AUTHORS.txt)                  *
 *                                                                         *
 *   This file is part of LuxRender.                                       *
 *                                                                         *
 *   LuxRender is free software; you can redistribute it and/or modify     *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 3 of the License, or     *
 *   any later version.                                                    *
 *                                                                         *
 *   LuxRender is distributed in the hope that it will be useful,          *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the          *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program. If not, see <http://www.gnu.org/licenses/>   *
 *                                                                         *
 *   This project is based on PBRT; see <http://www.pbrt.org>              *
 ***************************************************************************/

// In register SIMD transposes.

#ifndef LUX2_CORE_MATH_SIMD_TRANSPOSE_H
#define LUX2_CORE_MATH_SIMD_TRANSPOSE_H

#include "core/math/vecp.h"

#include <immintrin.h>

#include <cstdint>

namespace lux2
{
#if defined(__AVX512F__)
    // 16 records x 16 words -> out[w] holds word w of all 16 records.
    inline void Transpose16x16Shuffle(const __m512 in[16], __m512 out[16])
    {
        __m512 r0 = in[0], r1 = in[1], r2 = in[2], r3 = in[3];
        __m512 r4 = in[4], r5 = in[5], r6 = in[6], r7 = in[7];
        __m512 r8 = in[8], r9 = in[9], ra = in[10], rb = in[11];
        __m512 rc = in[12], rd = in[13], re = in[14], rf = in[15];

        __m512 t0 = _mm512_unpacklo_ps(r0, r1);
        __m512 t1 = _mm512_unpackhi_ps(r0, r1);
        __m512 t2 = _mm512_unpacklo_ps(r2, r3);
        __m512 t3 = _mm512_unpackhi_ps(r2, r3);
        __m512 t4 = _mm512_unpacklo_ps(r4, r5);
        __m512 t5 = _mm512_unpackhi_ps(r4, r5);
        __m512 t6 = _mm512_unpacklo_ps(r6, r7);
        __m512 t7 = _mm512_unpackhi_ps(r6, r7);
        __m512 t8 = _mm512_unpacklo_ps(r8, r9);
        __m512 t9 = _mm512_unpackhi_ps(r8, r9);
        __m512 ta = _mm512_unpacklo_ps(ra, rb);
        __m512 tb = _mm512_unpackhi_ps(ra, rb);
        __m512 tc = _mm512_unpacklo_ps(rc, rd);
        __m512 td = _mm512_unpackhi_ps(rc, rd);
        __m512 te = _mm512_unpacklo_ps(re, rf);
        __m512 tf = _mm512_unpackhi_ps(re, rf);

        __m512 g = _mm512_shuffle_ps(t0, t2, _MM_SHUFFLE(1, 0, 1, 0));
        __m512 h = _mm512_shuffle_ps(t0, t2, _MM_SHUFFLE(3, 2, 3, 2));
        __m512 i = _mm512_shuffle_ps(t1, t3, _MM_SHUFFLE(1, 0, 1, 0));
        __m512 j = _mm512_shuffle_ps(t1, t3, _MM_SHUFFLE(3, 2, 3, 2));
        __m512 k = _mm512_shuffle_ps(t4, t6, _MM_SHUFFLE(1, 0, 1, 0));
        __m512 l = _mm512_shuffle_ps(t4, t6, _MM_SHUFFLE(3, 2, 3, 2));
        __m512 m = _mm512_shuffle_ps(t5, t7, _MM_SHUFFLE(1, 0, 1, 0));
        __m512 n = _mm512_shuffle_ps(t5, t7, _MM_SHUFFLE(3, 2, 3, 2));
        __m512 o = _mm512_shuffle_ps(t8, ta, _MM_SHUFFLE(1, 0, 1, 0));
        __m512 p = _mm512_shuffle_ps(t8, ta, _MM_SHUFFLE(3, 2, 3, 2));
        __m512 q = _mm512_shuffle_ps(t9, tb, _MM_SHUFFLE(1, 0, 1, 0));
        __m512 rr_ = _mm512_shuffle_ps(t9, tb, _MM_SHUFFLE(3, 2, 3, 2));
        __m512 s = _mm512_shuffle_ps(tc, te, _MM_SHUFFLE(1, 0, 1, 0));
        __m512 tt = _mm512_shuffle_ps(tc, te, _MM_SHUFFLE(3, 2, 3, 2));
        __m512 u = _mm512_shuffle_ps(td, tf, _MM_SHUFFLE(1, 0, 1, 0));
        __m512 v = _mm512_shuffle_ps(td, tf, _MM_SHUFFLE(3, 2, 3, 2));

        t0 = _mm512_shuffle_f32x4(g, k, _MM_SHUFFLE(2, 0, 2, 0));
        t1 = _mm512_shuffle_f32x4(o, s, _MM_SHUFFLE(2, 0, 2, 0));
        t2 = _mm512_shuffle_f32x4(h, l, _MM_SHUFFLE(2, 0, 2, 0));
        t3 = _mm512_shuffle_f32x4(p, tt, _MM_SHUFFLE(2, 0, 2, 0));
        t4 = _mm512_shuffle_f32x4(i, m, _MM_SHUFFLE(2, 0, 2, 0));
        t5 = _mm512_shuffle_f32x4(q, u, _MM_SHUFFLE(2, 0, 2, 0));
        t6 = _mm512_shuffle_f32x4(j, n, _MM_SHUFFLE(2, 0, 2, 0));
        t7 = _mm512_shuffle_f32x4(rr_, v, _MM_SHUFFLE(2, 0, 2, 0));
        t8 = _mm512_shuffle_f32x4(g, k, _MM_SHUFFLE(3, 1, 3, 1));
        t9 = _mm512_shuffle_f32x4(o, s, _MM_SHUFFLE(3, 1, 3, 1));
        ta = _mm512_shuffle_f32x4(h, l, _MM_SHUFFLE(3, 1, 3, 1));
        tb = _mm512_shuffle_f32x4(p, tt, _MM_SHUFFLE(3, 1, 3, 1));
        tc = _mm512_shuffle_f32x4(i, m, _MM_SHUFFLE(3, 1, 3, 1));
        td = _mm512_shuffle_f32x4(q, u, _MM_SHUFFLE(3, 1, 3, 1));
        te = _mm512_shuffle_f32x4(j, n, _MM_SHUFFLE(3, 1, 3, 1));
        tf = _mm512_shuffle_f32x4(rr_, v, _MM_SHUFFLE(3, 1, 3, 1));

        r0 = _mm512_shuffle_f32x4(t0, t1, _MM_SHUFFLE(2, 0, 2, 0));
        r1 = _mm512_shuffle_f32x4(t2, t3, _MM_SHUFFLE(2, 0, 2, 0));
        r2 = _mm512_shuffle_f32x4(t4, t5, _MM_SHUFFLE(2, 0, 2, 0));
        r3 = _mm512_shuffle_f32x4(t6, t7, _MM_SHUFFLE(2, 0, 2, 0));
        r4 = _mm512_shuffle_f32x4(t8, t9, _MM_SHUFFLE(2, 0, 2, 0));
        r5 = _mm512_shuffle_f32x4(ta, tb, _MM_SHUFFLE(2, 0, 2, 0));
        r6 = _mm512_shuffle_f32x4(tc, td, _MM_SHUFFLE(2, 0, 2, 0));
        r7 = _mm512_shuffle_f32x4(te, tf, _MM_SHUFFLE(2, 0, 2, 0));
        r8 = _mm512_shuffle_f32x4(t0, t1, _MM_SHUFFLE(3, 1, 3, 1));
        r9 = _mm512_shuffle_f32x4(t2, t3, _MM_SHUFFLE(3, 1, 3, 1));
        ra = _mm512_shuffle_f32x4(t4, t5, _MM_SHUFFLE(3, 1, 3, 1));
        rb = _mm512_shuffle_f32x4(t6, t7, _MM_SHUFFLE(3, 1, 3, 1));
        rc = _mm512_shuffle_f32x4(t8, t9, _MM_SHUFFLE(3, 1, 3, 1));
        rd = _mm512_shuffle_f32x4(ta, tb, _MM_SHUFFLE(3, 1, 3, 1));
        re = _mm512_shuffle_f32x4(tc, td, _MM_SHUFFLE(3, 1, 3, 1));
        rf = _mm512_shuffle_f32x4(te, tf, _MM_SHUFFLE(3, 1, 3, 1));

        out[0] = r0;
        out[1] = r1;
        out[2] = r2;
        out[3] = r3;
        out[4] = r4;
        out[5] = r5;
        out[6] = r6;
        out[7] = r7;
        out[8] = r8;
        out[9] = r9;
        out[10] = ra;
        out[11] = rb;
        out[12] = rc;
        out[13] = rd;
        out[14] = re;
        out[15] = rf;
    }

    // 16 records x 8 words -> out[w] holds word w of all 16 records.
    inline void Transpose16x8Paired(const __m512 rows[8], __m512 out[8])
    {
        const __m512 a0 = _mm512_unpacklo_ps(rows[0], rows[1]);
        const __m512 a1 = _mm512_unpackhi_ps(rows[0], rows[1]);
        const __m512 a2 = _mm512_unpacklo_ps(rows[2], rows[3]);
        const __m512 a3 = _mm512_unpackhi_ps(rows[2], rows[3]);
        const __m512 b0 = _mm512_unpacklo_ps(rows[4], rows[5]);
        const __m512 b1 = _mm512_unpackhi_ps(rows[4], rows[5]);
        const __m512 b2 = _mm512_unpacklo_ps(rows[6], rows[7]);
        const __m512 b3 = _mm512_unpackhi_ps(rows[6], rows[7]);

        const __m512 t0 = _mm512_shuffle_ps(a0, a2, _MM_SHUFFLE(1, 0, 1, 0));
        const __m512 t1 = _mm512_shuffle_ps(a0, a2, _MM_SHUFFLE(3, 2, 3, 2));
        const __m512 t2 = _mm512_shuffle_ps(a1, a3, _MM_SHUFFLE(1, 0, 1, 0));
        const __m512 t3 = _mm512_shuffle_ps(a1, a3, _MM_SHUFFLE(3, 2, 3, 2));
        const __m512 u0 = _mm512_shuffle_ps(b0, b2, _MM_SHUFFLE(1, 0, 1, 0));
        const __m512 u1 = _mm512_shuffle_ps(b0, b2, _MM_SHUFFLE(3, 2, 3, 2));
        const __m512 u2 = _mm512_shuffle_ps(b1, b3, _MM_SHUFFLE(1, 0, 1, 0));
        const __m512 u3 = _mm512_shuffle_ps(b1, b3, _MM_SHUFFLE(3, 2, 3, 2));

        out[0] = _mm512_shuffle_f32x4(t0, u0, _MM_SHUFFLE(2, 0, 2, 0));
        out[1] = _mm512_shuffle_f32x4(t1, u1, _MM_SHUFFLE(2, 0, 2, 0));
        out[2] = _mm512_shuffle_f32x4(t2, u2, _MM_SHUFFLE(2, 0, 2, 0));
        out[3] = _mm512_shuffle_f32x4(t3, u3, _MM_SHUFFLE(2, 0, 2, 0));
        out[4] = _mm512_shuffle_f32x4(t0, u0, _MM_SHUFFLE(3, 1, 3, 1));
        out[5] = _mm512_shuffle_f32x4(t1, u1, _MM_SHUFFLE(3, 1, 3, 1));
        out[6] = _mm512_shuffle_f32x4(t2, u2, _MM_SHUFFLE(3, 1, 3, 1));
        out[7] = _mm512_shuffle_f32x4(t3, u3, _MM_SHUFFLE(3, 1, 3, 1));
    }

    // Exact inverse of Transpose16x8Paired: field-major in[w] back to the
    // paired rows described above.
    inline void Untranspose16x8Paired(const __m512 in[8], __m512 rows[8])
    {
        // Undo stage 3: t[c] = blocks {in[c].0, in[4+c].0, in[c].1, in[4+c].1},
        //               u[c] = blocks {in[c].2, in[4+c].2, in[c].3, in[4+c].3}.
        const __m512i ti = _mm512_setr_epi32(0, 1, 2, 3, 16, 17, 18, 19,
                                             4, 5, 6, 7, 20, 21, 22, 23);
        const __m512i ui = _mm512_setr_epi32(8, 9, 10, 11, 24, 25, 26, 27,
                                             12, 13, 14, 15, 28, 29, 30, 31);
        const __m512 t0 = _mm512_permutex2var_ps(in[0], ti, in[4]);
        const __m512 t1 = _mm512_permutex2var_ps(in[1], ti, in[5]);
        const __m512 t2 = _mm512_permutex2var_ps(in[2], ti, in[6]);
        const __m512 t3 = _mm512_permutex2var_ps(in[3], ti, in[7]);
        const __m512 u0 = _mm512_permutex2var_ps(in[0], ui, in[4]);
        const __m512 u1 = _mm512_permutex2var_ps(in[1], ui, in[5]);
        const __m512 u2 = _mm512_permutex2var_ps(in[2], ui, in[6]);
        const __m512 u3 = _mm512_permutex2var_ps(in[3], ui, in[7]);

        // In-lane 4x4 transpose is an involution.
        const __m512 p0 = _mm512_unpacklo_ps(t0, t1);
        const __m512 p1 = _mm512_unpackhi_ps(t0, t1);
        const __m512 p2 = _mm512_unpacklo_ps(t2, t3);
        const __m512 p3 = _mm512_unpackhi_ps(t2, t3);
        rows[0] = _mm512_shuffle_ps(p0, p2, _MM_SHUFFLE(1, 0, 1, 0));
        rows[1] = _mm512_shuffle_ps(p0, p2, _MM_SHUFFLE(3, 2, 3, 2));
        rows[2] = _mm512_shuffle_ps(p1, p3, _MM_SHUFFLE(1, 0, 1, 0));
        rows[3] = _mm512_shuffle_ps(p1, p3, _MM_SHUFFLE(3, 2, 3, 2));
        const __m512 q0 = _mm512_unpacklo_ps(u0, u1);
        const __m512 q1 = _mm512_unpackhi_ps(u0, u1);
        const __m512 q2 = _mm512_unpacklo_ps(u2, u3);
        const __m512 q3 = _mm512_unpackhi_ps(u2, u3);
        rows[4] = _mm512_shuffle_ps(q0, q2, _MM_SHUFFLE(1, 0, 1, 0));
        rows[5] = _mm512_shuffle_ps(q0, q2, _MM_SHUFFLE(3, 2, 3, 2));
        rows[6] = _mm512_shuffle_ps(q1, q3, _MM_SHUFFLE(1, 0, 1, 0));
        rows[7] = _mm512_shuffle_ps(q1, q3, _MM_SHUFFLE(3, 2, 3, 2));
    }

    // Two independent 8x8 transposes.
    inline void Transpose8x8Dual(const __m512 in[8], __m512 out[8])
    {
        const __m512 a0 = _mm512_unpacklo_ps(in[0], in[1]);
        const __m512 a1 = _mm512_unpackhi_ps(in[0], in[1]);
        const __m512 a2 = _mm512_unpacklo_ps(in[2], in[3]);
        const __m512 a3 = _mm512_unpackhi_ps(in[2], in[3]);
        const __m512 b0 = _mm512_unpacklo_ps(in[4], in[5]);
        const __m512 b1 = _mm512_unpackhi_ps(in[4], in[5]);
        const __m512 b2 = _mm512_unpacklo_ps(in[6], in[7]);
        const __m512 b3 = _mm512_unpackhi_ps(in[6], in[7]);

        const __m512 t0 = _mm512_shuffle_ps(a0, a2, _MM_SHUFFLE(1, 0, 1, 0));
        const __m512 t1 = _mm512_shuffle_ps(a0, a2, _MM_SHUFFLE(3, 2, 3, 2));
        const __m512 t2 = _mm512_shuffle_ps(a1, a3, _MM_SHUFFLE(1, 0, 1, 0));
        const __m512 t3 = _mm512_shuffle_ps(a1, a3, _MM_SHUFFLE(3, 2, 3, 2));
        const __m512 u0 = _mm512_shuffle_ps(b0, b2, _MM_SHUFFLE(1, 0, 1, 0));
        const __m512 u1 = _mm512_shuffle_ps(b0, b2, _MM_SHUFFLE(3, 2, 3, 2));
        const __m512 u2 = _mm512_shuffle_ps(b1, b3, _MM_SHUFFLE(1, 0, 1, 0));
        const __m512 u3 = _mm512_shuffle_ps(b1, b3, _MM_SHUFFLE(3, 2, 3, 2));

        // 128 bit blocks {t.0, u.0, t.2, u.2} and {t.1, u.1, t.3, u.3}.
        const __m512i lo = _mm512_setr_epi32(0, 1, 2, 3, 16, 17, 18, 19,
                                             8, 9, 10, 11, 24, 25, 26, 27);
        const __m512i hi = _mm512_setr_epi32(4, 5, 6, 7, 20, 21, 22, 23,
                                             12, 13, 14, 15, 28, 29, 30, 31);
        out[0] = _mm512_permutex2var_ps(t0, lo, u0);
        out[1] = _mm512_permutex2var_ps(t1, lo, u1);
        out[2] = _mm512_permutex2var_ps(t2, lo, u2);
        out[3] = _mm512_permutex2var_ps(t3, lo, u3);
        out[4] = _mm512_permutex2var_ps(t0, hi, u0);
        out[5] = _mm512_permutex2var_ps(t1, hi, u1);
        out[6] = _mm512_permutex2var_ps(t2, hi, u2);
        out[7] = _mm512_permutex2var_ps(t3, hi, u3);
    }

 #endif // __AVX512F__

#if defined(__AVX2__)
    // 8 records x 8 words -> out[w] holds word w of all 8 records.
    // Register form.
    inline void Transpose8x8(const __m256 in[8], __m256 out[8])
    {
        __m256 r0 = in[0], r1 = in[1], r2 = in[2], r3 = in[3];
        __m256 r4 = in[4], r5 = in[5], r6 = in[6], r7 = in[7];

        __m256 t0 = _mm256_unpacklo_ps(r0, r1);
        __m256 t1 = _mm256_unpackhi_ps(r0, r1);
        __m256 t2 = _mm256_unpacklo_ps(r2, r3);
        __m256 t3 = _mm256_unpackhi_ps(r2, r3);
        __m256 t4 = _mm256_unpacklo_ps(r4, r5);
        __m256 t5 = _mm256_unpackhi_ps(r4, r5);
        __m256 t6 = _mm256_unpacklo_ps(r6, r7);
        __m256 t7 = _mm256_unpackhi_ps(r6, r7);

        __m256 t8 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(1, 0, 1, 0));
        __m256 t9 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(3, 2, 3, 2));
        __m256 ta = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(1, 0, 1, 0));
        __m256 tb = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(3, 2, 3, 2));
        __m256 tc = _mm256_shuffle_ps(t4, t6, _MM_SHUFFLE(1, 0, 1, 0));
        __m256 td = _mm256_shuffle_ps(t4, t6, _MM_SHUFFLE(3, 2, 3, 2));
        __m256 te = _mm256_shuffle_ps(t5, t7, _MM_SHUFFLE(1, 0, 1, 0));
        __m256 tf = _mm256_shuffle_ps(t5, t7, _MM_SHUFFLE(3, 2, 3, 2));

        r0 = _mm256_permute2f128_ps(t8, tc, _MM_SHUFFLE(0, 2, 0, 0));
        r1 = _mm256_permute2f128_ps(t9, td, _MM_SHUFFLE(0, 2, 0, 0));
        r2 = _mm256_permute2f128_ps(ta, te, _MM_SHUFFLE(0, 2, 0, 0));
        r3 = _mm256_permute2f128_ps(tb, tf, _MM_SHUFFLE(0, 2, 0, 0));
        r4 = _mm256_permute2f128_ps(t8, tc, _MM_SHUFFLE(0, 3, 0, 1));
        r5 = _mm256_permute2f128_ps(t9, td, _MM_SHUFFLE(0, 3, 0, 1));
        r6 = _mm256_permute2f128_ps(ta, te, _MM_SHUFFLE(0, 3, 0, 1));
        r7 = _mm256_permute2f128_ps(tb, tf, _MM_SHUFFLE(0, 3, 0, 1));

        out[0] = r0;
        out[1] = r1;
        out[2] = r2;
        out[3] = r3;
        out[4] = r4;
        out[5] = r5;
        out[6] = r6;
        out[7] = r7;
    }
#endif // __AVX2__

#if defined(__AVX512F__)
    using SimdVec = __m512;
    constexpr int SimdLanes = 16;
#elif defined(__AVX2__)
    using SimdVec = __m256;
    constexpr int SimdLanes = 8;
#endif

#if defined(__AVX512F__) || defined(__AVX2__)
    // Packet mask -> lane bitset (bit i == lane i).
    inline unsigned LaneBits(const MaskP &m)
    {
        return m.bitmask_();
    }

    // Inverse of LaneBits, so lane bitset -> packet mask.
    inline MaskP BitsToMask(unsigned bits)
    {
        const UInt32P lane = enoki::arange<UInt32P>();
        return enoki::neq(UInt32P(bits) & (UInt32P(1u) << lane), UInt32P(0u));
    }

    // Exclusive rank of each lane among the set lanes of m.
    inline UInt32P LaneRank(const MaskP &m)
    {
        const UInt32P ones = select(m, UInt32P(1u), UInt32P(0u));
        return psum(ones) - ones;
    }

    // Load one record per lane and transpose to field-major where f[w] holds
    // word w of every lane. recA[i] is lane i's record index; laneBits has
    // bit i set for active lanes.

    // Records must be a whole number of 8-word half tiles (RecordGranule).
    constexpr int RecordGranule = 8;

#if defined(__AVX512F__)
    namespace transpose_detail
    {
        // Two 8-word records in one vector: [ *lo | *hi ]; inactive -> zero.
        inline __m512 LoadPair8(const std::uint32_t *lo, bool aLo,
                                const std::uint32_t *hi, bool aHi)
        {
            const __m256 l = aLo ? _mm256_loadu_ps(reinterpret_cast<const float *>(lo))
                                 : _mm256_setzero_ps();
            const __m256 h = aHi ? _mm256_loadu_ps(reinterpret_cast<const float *>(hi))
                                 : _mm256_setzero_ps();
            return _mm512_castpd_ps(_mm512_insertf64x4(
                _mm512_castps_pd(_mm512_castps256_ps512(l)),
                _mm256_castps_pd(h), 1));
        }
    } // namespace transpose_detail
#endif

    // Loads RECORD_WORDS words from each of up to 16 records.
    template <int RECORD_WORDS, int STRIDE = RECORD_WORDS>
    inline void LoadRecords(SimdVec f[RECORD_WORDS], const std::uint32_t *base,
                            const std::uint32_t *recA, unsigned laneBits)
    {
        static_assert(RECORD_WORDS % RecordGranule == 0,
                      "record must be a whole number of 8-word half tiles");
        static_assert(STRIDE >= RECORD_WORDS,
                      "STRIDE must cover the loaded words");
#if defined(__AVX512F__)
        constexpr int TILES = RECORD_WORDS / SimdLanes;
        constexpr bool HALF = (RECORD_WORDS % SimdLanes) != 0;
        for (int t = 0; t < TILES; ++t)
        {
            SimdVec rows[SimdLanes];
            const std::size_t off = std::size_t(SimdLanes) * t;
            for (int i = 0; i < SimdLanes; ++i)
                rows[i] = _mm512_maskz_loadu_ps(
                    (laneBits & (1u << i)) ? __mmask16(0xFFFFu) : __mmask16(0u),
                    reinterpret_cast<const float *>(
                        base + std::size_t(recA[i]) * STRIDE + off));
            Transpose16x16Shuffle(rows, f + off);
        }
        if constexpr (HALF)
        {
            // 16 records x 8 words at word offset 16 * TILES.
            constexpr std::size_t off = std::size_t(SimdLanes) * TILES;
            auto P = [&](int i)
            { return base + std::size_t(recA[i]) * STRIDE + off; };
            auto A = [&](int i) { return (laneBits >> i & 1u) != 0u; };
            SimdVec rows[8];
            for (int j = 0; j < 4; ++j)
            {
                rows[j] = transpose_detail::LoadPair8(P(j), A(j), P(j + 4), A(j + 4));
                rows[4 + j] = transpose_detail::LoadPair8(P(8 + j), A(8 + j),
                                                          P(12 + j), A(12 + j));
            }
            Transpose16x8Paired(rows, f + off);
        }
#else
        constexpr int TILES = RECORD_WORDS / SimdLanes;
        for (int t = 0; t < TILES; ++t)
        {
            SimdVec rows[SimdLanes];
            const std::size_t off = std::size_t(SimdLanes) * t;
            for (int i = 0; i < SimdLanes; ++i)
                rows[i] = (laneBits & (1u << i))
                              ? _mm256_castsi256_ps(_mm256_loadu_si256(
                                    reinterpret_cast<const __m256i *>(
                                        base + std::size_t(recA[i]) * STRIDE + off)))
                              : _mm256_setzero_ps();
            Transpose8x8(rows, f + off);
        }
#endif
    }

    // Inverse of LoadRecords.
    template <int RECORD_WORDS>
    inline void StoreRecords(std::uint32_t *base, const SimdVec f[RECORD_WORDS],
                             const std::uint32_t *recA, unsigned laneBits)
    {
        static_assert(RECORD_WORDS % RecordGranule == 0,
                      "record must be a whole number of 8-word half tiles");
        constexpr int TILES = RECORD_WORDS / SimdLanes;
#if defined(__AVX512F__)
        constexpr bool HALF = (RECORD_WORDS % SimdLanes) != 0;
        if constexpr (HALF)
        {
            constexpr std::size_t off = std::size_t(SimdLanes) * TILES;
            SimdVec rows[8];
            Untranspose16x8Paired(f + off, rows);
            auto P = [&](int i)
            { return reinterpret_cast<float *>(
                  base + std::size_t(recA[i]) * RECORD_WORDS + off); };
            auto A = [&](int i) { return (laneBits >> i & 1u) != 0u; };
            for (int j = 0; j < 4; ++j)
            {
                if (A(j))
                    _mm256_storeu_ps(P(j), _mm512_castps512_ps256(rows[j]));
                if (A(j + 4))
                    _mm256_storeu_ps(P(j + 4), _mm256_castpd_ps(_mm512_extractf64x4_pd(
                                                   _mm512_castps_pd(rows[j]), 1)));
                if (A(8 + j))
                    _mm256_storeu_ps(P(8 + j), _mm512_castps512_ps256(rows[4 + j]));
                if (A(12 + j))
                    _mm256_storeu_ps(P(12 + j), _mm256_castpd_ps(_mm512_extractf64x4_pd(
                                                    _mm512_castps_pd(rows[4 + j]), 1)));
            }
        }
#endif
        for (int t = 0; t < TILES; ++t)
        {
            SimdVec rows[SimdLanes];
            const std::size_t off = std::size_t(SimdLanes) * t;
#if defined(__AVX512F__)
            Transpose16x16Shuffle(f + off, rows);
            for (int i = 0; i < SimdLanes; ++i)
                _mm512_mask_storeu_ps(
                    reinterpret_cast<float *>(base +
                                              std::size_t(recA[i]) * RECORD_WORDS +
                                              off),
                    (laneBits & (1u << i)) ? __mmask16(0xFFFFu) : __mmask16(0u),
                    rows[i]);
#else
            Transpose8x8(f + off, rows);
            for (int i = 0; i < SimdLanes; ++i)
            {
                if (!(laneBits & (1u << i)))
                    continue;
                _mm256_storeu_si256(
                    reinterpret_cast<__m256i *>(
                        base + std::size_t(recA[i]) * RECORD_WORDS + off),
                    _mm256_castps_si256(rows[i]));
            }
#endif
        }
    }

    // out[j] = v[idx & (SimdLanes - 1)].
#if defined(__AVX512F__)
    inline SimdVec PermuteLanes(SimdVec v, __m512i idx)
    {
        return _mm512_permutexvar_ps(idx, v);
    }
#elif defined(__AVX2__)
    inline SimdVec PermuteLanes(SimdVec v, __m256i idx)
    {
        return _mm256_permutevar8x32_ps(v, idx);
    }
#endif

    // Reinterpret between float and integer vector bit patterns.
#if defined(__AVX512F__)
    inline __m512i RecBits(SimdVec v)
    {
        return _mm512_castps_si512(v);
    }
    inline SimdVec RecFromBits(__m512i v)
    {
        return _mm512_castsi512_ps(v);
    }
#else
    inline __m256i RecBits(SimdVec v)
    {
        return _mm256_castps_si256(v);
    }
    inline SimdVec RecFromBits(__m256i v)
    {
        return _mm256_castsi256_ps(v);
    }
#endif
#endif // transposed record support

} // namespace lux2

#endif // LUX2_CORE_MATH_SIMD_TRANSPOSE_H
