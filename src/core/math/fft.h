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

// Batched complex FFT.

#ifndef LUX2_CORE_MATH_FFT_H
#define LUX2_CORE_MATH_FFT_H

#include "core/math/simd_transpose.h"
#include "core/math/vecp.h"

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <utility>
#include <vector>

namespace lux2
{
    namespace fft_detail
    {
        // The FFT operates on the packet type.
        using V = FloatP;
        constexpr int kLanes = PACKET_WIDTH;

        // One sample of the L lane signals.
        struct CVec
        {
            V re, im;
        };

        inline CVec VAddC(CVec a, CVec b)
        {
            return {a.re + b.re, a.im + b.im};
        }

        inline CVec VSubC(CVec a, CVec b)
        {
            return {a.re - b.re, a.im - b.im};
        }

        // Multiply by the scalar twiddle wr + i*wi.
        inline CVec VMulW(CVec a, float wr, float wi)
        {
            const V r(wr), i(wi);
            return {enoki::fmsub(a.re, r, a.im * i),
                    enoki::fmadd(a.re, i, a.im * r)};
        }

        // In register L * L tile transpose (rows become lanes).
        inline void TransposeTile(V *v)
        {
#if defined(__AVX512F__)
            Transpose16x16Shuffle(reinterpret_cast<__m512 *>(v),
                                  reinterpret_cast<__m512 *>(v));
#else
            Transpose8x8(reinterpret_cast<__m256 *>(v),
                         reinterpret_cast<__m256 *>(v));
#endif
        }
    } // namespace fft_detail

    inline bool IsPowerOfTwo(int n)
    {
        return n > 0 && (n & (n - 1)) == 0;
    }

    inline int NextPowerOfTwo(int n)
    {
        int p = 1;
        while (p < n)
            p <<= 1;
        return p;
    }

    // Batched 1D complex DFT of fft_detail::kLanes independent signals
    // of length n, one signal per SIMD lane.
    class FFTPlan
    {
    public:
        using V = fft_detail::V;

        // n must be a power of two >= 2.
        explicit FFTPlan(int n) : m_n(n), m_twRe(size_t(n)), m_twIm(size_t(n))
        {
            assert(IsPowerOfTwo(n) && n >= 2);
            // e^{-2 pi i k / n}, built one packet at a time.
            const V step(float(-2.0 * M_PI / double(n)));
            for (int k = 0; k < n; k += fft_detail::kLanes)
            {
                const V idx = enoki::arange<V>() + V(float(k));
                const V ang = idx * step;
                const MaskP tail = idx < V(float(n));
                enoki::store_unaligned(m_twRe.data() + k, enoki::cos(ang), tail);
                enoki::store_unaligned(m_twIm.data() + k, enoki::sin(ang), tail);
            }
        }

        int N() const { return m_n; }

        // Forward DFT. re[k]/im[k] hold sample k of every lane signal.
        void Forward(V *re, V *im, V *scratch) const
        {
            using namespace fft_detail;
            const int n = m_n;
            V *xR = re, *xI = im;
            V *yR = scratch, *yI = scratch + n;

            int s = 1, len = n;
            for (; len >= 4; len /= 4, s *= 4)
            {
                const int m = len / 4;
                for (int p = 0; p < m; ++p)
                {
                    const float w1r = m_twRe[p * s], w1i = m_twIm[p * s];
                    const float w2r = m_twRe[2 * p * s],
                                w2i = m_twIm[2 * p * s];
                    const float w3r = m_twRe[3 * p * s],
                                w3i = m_twIm[3 * p * s];
                    for (int q = 0; q < s; ++q)
                    {
                        const CVec a{xR[q + s * p], xI[q + s * p]};
                        const CVec b{xR[q + s * (p + m)],
                                     xI[q + s * (p + m)]};
                        const CVec c{xR[q + s * (p + 2 * m)],
                                     xI[q + s * (p + 2 * m)]};
                        const CVec d{xR[q + s * (p + 3 * m)],
                                     xI[q + s * (p + 3 * m)]};

                        const CVec apc = VAddC(a, c), amc = VSubC(a, c);
                        const CVec bpd = VAddC(b, d), bmd = VSubC(b, d);
                        // t1 = amc - i*bmd, t3 = amc + i*bmd
                        const CVec t1{amc.re + bmd.im, amc.im - bmd.re};
                        const CVec t3{amc.re - bmd.im, amc.im + bmd.re};

                        yR[q + s * (4 * p)] = apc.re + bpd.re;
                        yI[q + s * (4 * p)] = apc.im + bpd.im;
                        const CVec o1 = VMulW(t1, w1r, w1i);
                        yR[q + s * (4 * p + 1)] = o1.re;
                        yI[q + s * (4 * p + 1)] = o1.im;
                        const CVec o2 = VMulW(VSubC(apc, bpd), w2r, w2i);
                        yR[q + s * (4 * p + 2)] = o2.re;
                        yI[q + s * (4 * p + 2)] = o2.im;
                        const CVec o3 = VMulW(t3, w3r, w3i);
                        yR[q + s * (4 * p + 3)] = o3.re;
                        yI[q + s * (4 * p + 3)] = o3.im;
                    }
                }
                std::swap(xR, yR);
                std::swap(xI, yI);
            }
            if (len == 2)
            {
                for (int q = 0; q < s; ++q)
                {
                    const CVec a{xR[q], xI[q]}, b{xR[q + s], xI[q + s]};
                    const CVec lo = VAddC(a, b), hi = VSubC(a, b);
                    yR[q] = lo.re;
                    yI[q] = lo.im;
                    yR[q + s] = hi.re;
                    yI[q + s] = hi.im;
                }
                std::swap(xR, yR);
                std::swap(xI, yI);
            }

            // Land the result in the caller's buffers.
            if (xR != re)
                std::memcpy(re, xR, sizeof(V) * size_t(n));
            if (xI != im)
                std::memcpy(im, xI, sizeof(V) * size_t(n));
        }

        // Inverse DFT.
        void Inverse(V *re, V *im, V *scratch) const
        {
            Forward(im, re, scratch);
            const V scale(1.f / float(m_n));
            for (int k = 0; k < m_n; ++k)
            {
                re[k] *= scale;
                im[k] *= scale;
            }
        }

    private:
        int m_n;
        // e^{-2 pi i k / n}
        std::vector<float> m_twRe, m_twIm;
    };

    // 2D complex DFT over separate float planes of size W * H.
    class FFT2DPlan
    {
    public:
        FFT2DPlan(int w, int h) : m_rows(w), m_cols(h), m_w(w), m_h(h)
        {
            assert(IsPowerOfTwo(w) && w >= fft_detail::kLanes);
            assert(IsPowerOfTwo(h) && h >= fft_detail::kLanes);
        }

        int W() const { return m_w; }
        int H() const { return m_h; }

        // Inplace forward DFT of the planes.
        void Forward(float *re, float *im) const
        {
            using namespace fft_detail;
            const int W = m_w, H = m_h;

            // L rows per task, lane j = row y0 + j.
            tbb::parallel_for(tbb::blocked_range<int>(0, H / kLanes),
                              [&](const tbb::blocked_range<int> &blocks)
                              {
                                  const size_t nw = size_t(W);
                                  std::vector<V> sr(nw), si(nw);
                                  std::vector<V> scr(2 * nw);
                                  for (int yb = blocks.begin();
                                       yb != blocks.end(); ++yb)
                                  {
                                      const int y0 = yb * kLanes;
                                      for (int x0 = 0; x0 < W;
                                           x0 += kLanes)
                                      {
                                          V vr[kLanes], vi[kLanes];
                                          for (int j = 0; j < kLanes; ++j)
                                          {
                                              const size_t o =
                                                  size_t(y0 + j) * W + x0;
                                              vr[j] = enoki::load_unaligned<V>(re + o);
                                              vi[j] = enoki::load_unaligned<V>(im + o);
                                          }
                                          TransposeTile(vr);
                                          TransposeTile(vi);
                                          for (int k = 0; k < kLanes; ++k)
                                          {
                                              sr[x0 + k] = vr[k];
                                              si[x0 + k] = vi[k];
                                          }
                                      }
                                      m_rows.Forward(sr.data(), si.data(),
                                                     scr.data());
                                      for (int x0 = 0; x0 < W;
                                           x0 += kLanes)
                                      {
                                          V vr[kLanes], vi[kLanes];
                                          for (int k = 0; k < kLanes; ++k)
                                          {
                                              vr[k] = sr[x0 + k];
                                              vi[k] = si[x0 + k];
                                          }
                                          TransposeTile(vr);
                                          TransposeTile(vi);
                                          for (int j = 0; j < kLanes; ++j)
                                          {
                                              const size_t o =
                                                  size_t(y0 + j) * W + x0;
                                              enoki::store_unaligned(re + o, vr[j]);
                                              enoki::store_unaligned(im + o, vi[j]);
                                          }
                                      }
                                  }
                              });

            // L columns per task, lane j = column x0 + j.
            tbb::parallel_for(tbb::blocked_range<int>(0, W / kLanes),
                              [&](const tbb::blocked_range<int> &blocks)
                              {
                                  const size_t nh = size_t(H);
                                  std::vector<V> sr(nh), si(nh);
                                  std::vector<V> scr(2 * nh);
                                  for (int xb = blocks.begin();
                                       xb != blocks.end(); ++xb)
                                  {
                                      const int x0 = xb * kLanes;
                                      for (int y = 0; y < H; ++y)
                                      {
                                          const size_t o =
                                              size_t(y) * W + x0;
                                          sr[y] = enoki::load_unaligned<V>(re + o);
                                          si[y] = enoki::load_unaligned<V>(im + o);
                                      }
                                      m_cols.Forward(sr.data(), si.data(),
                                                     scr.data());
                                      for (int y = 0; y < H; ++y)
                                      {
                                          const size_t o =
                                              size_t(y) * W + x0;
                                          enoki::store_unaligned(re + o, sr[y]);
                                          enoki::store_unaligned(im + o, si[y]);
                                      }
                                  }
                              });
        }

        // Inplace inverse DFT, including 1/(W*H) scale.
        void Inverse(float *re, float *im) const
        {
            using namespace fft_detail;
            Forward(im, re);
            const size_t n = size_t(m_w) * size_t(m_h);
            const float inv = 1.f / float(n);
            tbb::parallel_for(
                tbb::blocked_range<size_t>(0, n, 16384),
                [&](const tbb::blocked_range<size_t> &r)
                {
                    for (size_t i = r.begin(); i != r.end(); ++i)
                    {
                        re[i] *= inv;
                        im[i] *= inv;
                    }
                });
        }

    private:
        FFTPlan m_rows, m_cols;
        int m_w, m_h;
    };

    // Pointwise complex product a *= b over n samples in float planes.
    inline void ComplexMul(float *ar, float *ai, const float *br,
                           const float *bi, size_t n)
    {
        using V = fft_detail::V;
        constexpr size_t kLanes = size_t(fft_detail::kLanes);
        assert(n % kLanes == 0);
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, n, 16384),
            [&](const tbb::blocked_range<size_t> &r)
            {
                size_t k = r.begin();
                for (; k + kLanes <= r.end(); k += kLanes)
                {
                    const V xr = enoki::load_unaligned<V>(ar + k);
                    const V xi = enoki::load_unaligned<V>(ai + k);
                    const V yr = enoki::load_unaligned<V>(br + k);
                    const V yi = enoki::load_unaligned<V>(bi + k);
                    enoki::store_unaligned(ar + k,
                                           enoki::fmsub(xr, yr, xi * yi));
                    enoki::store_unaligned(ai + k,
                                           enoki::fmadd(xr, yi, xi * yr));
                }
                // Masked tail for a range boundary that is not lane aligned.
                if (k != r.end())
                {
                    const MaskP m = enoki::arange<UInt32P>() <
                                    UInt32P(uint32_t(r.end() - k));
                    const V xr = enoki::load_unaligned<V>(ar + k, m);
                    const V xi = enoki::load_unaligned<V>(ai + k, m);
                    const V yr = enoki::load_unaligned<V>(br + k, m);
                    const V yi = enoki::load_unaligned<V>(bi + k, m);
                    enoki::store_unaligned(ar + k,
                                           enoki::fmsub(xr, yr, xi * yi), m);
                    enoki::store_unaligned(ai + k,
                                           enoki::fmadd(xr, yi, xi * yr), m);
                }
            });
    }

} // namespace lux2

#endif // LUX2_CORE_MATH_FFT_H
