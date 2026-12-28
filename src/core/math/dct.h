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

// Orthonormal 8x8 DCT-II over float planes.

#ifndef LUX2_CORE_MATH_DCT_H
#define LUX2_CORE_MATH_DCT_H

#include "core/math/simd_transpose.h"
#include "core/math/vecp.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <type_traits>

namespace lux2
{
    // Transform length. Also the side of a BM3D patch.
    constexpr int kDCT8 = 8;
    constexpr int kDCT8Area = kDCT8 * kDCT8;

    namespace dct8_detail
    {
        // One patch row.
        using Row = enoki::Packet<float, kDCT8>;
        // Two patch rows, A in the low half and B in the high half.
        using Wide = FloatP;

        static_assert(sizeof(Row) == 32,
                      "unexpected packet width");
    } // namespace dct8_detail

    // Orthonormal DCT-II matrix.
    class DCT8
    {
    public:
        DCT8()
        {
            for (int k = 0; k < kDCT8; ++k)
                for (int n = 0; n < kDCT8; ++n)
                    m[k][n] = float(std::sqrt((k ? 2.0 : 1.0) / kDCT8) *
                                    std::cos(M_PI * (2 * n + 1) * k /
                                             (2.0 * kDCT8)));
        }

        const float *operator[](int k) const { return m[k]; }

    private:
        float m[kDCT8][kDCT8];
    };

    // One kDCT8 point DCT down each lane.
    template <bool Inverse, typename V>
    inline void TransformRows(const DCT8 &t, V (&v)[kDCT8])
    {
        V out[kDCT8];
        for (int k = 0; k < kDCT8; ++k)
        {
            auto coef = [&](int n) { return V(Inverse ? t[n][k] : t[k][n]); };
            V acc = coef(0) * v[0];
            for (int n = 1; n < kDCT8; ++n)
                acc = enoki::fmadd(coef(n), v[n], acc);
            out[k] = acc;
        }
        std::copy(out, out + kDCT8, v);
    }

    // In register transpose between the two passes.
    template <typename V>
    inline void TransposeRows(V (&v)[kDCT8])
    {
        if constexpr (!std::is_same_v<V, dct8_detail::Row>)
        {
#if defined(__AVX512F__)
            Transpose8x8Dual(reinterpret_cast<const __m512 *>(v),
                             reinterpret_cast<__m512 *>(v));
#endif
        }
        else
        {
            Transpose8x8(reinterpret_cast<const __m256 *>(v),
                         reinterpret_cast<__m256 *>(v));
        }
    }

    // 2D DCT of one patch. The coefficients come out transposed.
    inline void ForwardPatch(const DCT8 &t, const float *src, int stride,
                             float *dst)
    {
        dct8_detail::Row v[kDCT8];
        for (int r = 0; r < kDCT8; ++r)
            v[r] = enoki::load_unaligned<dct8_detail::Row>(
                src + size_t(r) * stride);
        TransformRows<false>(t, v);
        TransposeRows(v);
        TransformRows<false>(t, v);
        for (int r = 0; r < kDCT8; ++r)
            enoki::store(dst + kDCT8 * r, v[r]);
    }

    inline void InversePatch(const DCT8 &t, float *p)
    {
        dct8_detail::Row v[kDCT8];
        for (int r = 0; r < kDCT8; ++r)
            v[r] = enoki::load<dct8_detail::Row>(p + kDCT8 * r);
        TransformRows<true>(t, v);
        TransposeRows(v);
        TransformRows<true>(t, v);
        for (int r = 0; r < kDCT8; ++r)
            enoki::store(p + kDCT8 * r, v[r]);
    }

#if defined(__AVX512F__)
    namespace dct8_detail
    {
        // insertf64x4 rather than insertf32x8.
        inline Wide Join(const Row &a, const Row &b)
        {
            Wide w;
            *reinterpret_cast<__m512 *>(&w) = _mm512_castpd_ps(
                _mm512_insertf64x4(
                    _mm512_castps_pd(_mm512_castps256_ps512(
                        *reinterpret_cast<const __m256 *>(&a))),
                    _mm256_castps_pd(*reinterpret_cast<const __m256 *>(&b)), 1));
            return w;
        }

        inline void Split(const Wide &w, float *a, float *b)
        {
            const __m512 r = *reinterpret_cast<const __m512 *>(&w);
            enoki::store(a, Row(_mm512_castps512_ps256(r)));
            enoki::store(b, Row(_mm256_castpd_ps(_mm512_extractf64x4_pd(
                                _mm512_castps_pd(r), 1))));
        }
    } // namespace dct8_detail

    inline void ForwardPair(const DCT8 &t, const float *srcA, const float *srcB,
                            int stride, float *dstA, float *dstB)
    {
        dct8_detail::Wide v[kDCT8];
        for (int r = 0; r < kDCT8; ++r)
            v[r] = dct8_detail::Join(
                enoki::load_unaligned<dct8_detail::Row>(
                    srcA + size_t(r) * stride),
                enoki::load_unaligned<dct8_detail::Row>(
                    srcB + size_t(r) * stride));
        TransformRows<false>(t, v);
        TransposeRows(v);
        TransformRows<false>(t, v);
        for (int r = 0; r < kDCT8; ++r)
            dct8_detail::Split(v[r], dstA + kDCT8 * r, dstB + kDCT8 * r);
    }

    inline void InversePair(const DCT8 &t, float *a, float *b)
    {
        dct8_detail::Wide v[kDCT8];
        for (int r = 0; r < kDCT8; ++r)
            v[r] = dct8_detail::Join(enoki::load<dct8_detail::Row>(a + kDCT8 * r),
                                     enoki::load<dct8_detail::Row>(b + kDCT8 * r));
        TransformRows<true>(t, v);
        TransposeRows(v);
        TransformRows<true>(t, v);
        for (int r = 0; r < kDCT8; ++r)
            dct8_detail::Split(v[r], a + kDCT8 * r, b + kDCT8 * r);
    }
#endif

    // Whole matched group of one plane.
    template <typename Src>
    inline void ForwardGroup(const DCT8 &t, const float *plane, int stride,
                             Src src, int n, float *g)
    {
        int i = 0;
#if defined(__AVX512F__)
        for (; i + 1 < n; i += 2)
            ForwardPair(t, src(i), src(i + 1), stride, g + size_t(i) * kDCT8Area,
                        g + size_t(i + 1) * kDCT8Area);
#endif
        for (; i < n; ++i)
            ForwardPatch(t, src(i), stride, g + size_t(i) * kDCT8Area);
    }

    inline void InverseGroup(const DCT8 &t, float *g, int n)
    {
        int i = 0;
#if defined(__AVX512F__)
        for (; i + 1 < n; i += 2)
            InversePair(t, g + size_t(i) * kDCT8Area,
                        g + size_t(i + 1) * kDCT8Area);
#endif
        for (; i < n; ++i)
            InversePatch(t, g + size_t(i) * kDCT8Area);
    }

} // namespace lux2

#endif // LUX2_CORE_MATH_DCT_H
