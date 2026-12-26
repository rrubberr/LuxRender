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

// Verifies the batched SIMD FFT against a direct double-precision DFT
// and a direct linear convolution.

#include "core/math/fft.h"

#include <cmath>
#include <complex>
#include <cstdlib>
#include <iostream>
#include <vector>

using namespace lux2;

namespace
{
    int g_failures = 0;

    void Check(bool cond, const char *what)
    {
        if (!cond)
        {
            std::cerr << "  FAIL: " << what << std::endl;
            ++g_failures;
        }
        else
        {
            std::cout << "  ok:   " << what << std::endl;
        }
    }

    using fft_detail::kLanes;
    using fft_detail::V;

    // Load L lane values from a scalar array.
    V LoadLane(const float *p)
    {
        return enoki::load_unaligned<V>(p);
    }

    void StoreLane(float *p, V v)
    {
        enoki::store_unaligned(p, v);
    }

    // Lane-major buffers for a batched 1D plan of length n.
    struct Batch
    {
        std::vector<V> re, im, scratch;
        Batch(int n)
            : re(size_t(n)), im(size_t(n)), scratch(2 * size_t(n))
        {
        }
    };

    // Deterministic pseudo-random in [-1, 1], distinct per lane.
    float Noise(int lane, int k, int salt)
    {
        const unsigned h = unsigned(lane) * 374761393u +
                           unsigned(k) * 668265263u +
                           unsigned(salt) * 2246822519u;
        const unsigned x = h ^ (h >> 13);
        return float(x & 0xFFFF) * (2.f / 65535.f) - 1.f;
    }

    // ------------------------------------------------------------------
    // 1D batched forward vs direct double DFT, one signal per lane.
    // ------------------------------------------------------------------
    void Check1DForward(int n)
    {
        std::vector<float> inR(size_t(kLanes) * n), inI(size_t(kLanes) * n);
        for (int j = 0; j < kLanes; ++j)
            for (int k = 0; k < n; ++k)
            {
                inR[size_t(j) * n + k] = Noise(j, k, 1);
                inI[size_t(j) * n + k] = Noise(j, k, 2);
            }

        // Lane-major vectors: sample k holds lane j value at position j.
        Batch b(n);
        std::vector<float> tmp(kLanes);
        for (int k = 0; k < n; ++k)
        {
            for (int j = 0; j < kLanes; ++j)
                tmp[j] = inR[size_t(j) * n + k];
            b.re[k] = LoadLane(tmp.data());
            for (int j = 0; j < kLanes; ++j)
                tmp[j] = inI[size_t(j) * n + k];
            b.im[k] = LoadLane(tmp.data());
        }

        FFTPlan plan(n);
        plan.Forward(b.re.data(), b.im.data(), b.scratch.data());

        double err = 0, ref = 0;
        std::vector<float> outR(kLanes), outI(kLanes);
        for (int j = 0; j < kLanes; ++j)
        {
            for (int u = 0; u < n; ++u)
            {
                std::complex<double> s(0.0, 0.0);
                for (int k = 0; k < n; ++k)
                {
                    const std::complex<double> z(
                        inR[size_t(j) * n + k], inI[size_t(j) * n + k]);
                    s += z * std::polar(1.0, -2.0 * M_PI * double(u * k % n) /
                                                double(n));
                }
                StoreLane(outR.data(), b.re[u]);
                StoreLane(outI.data(), b.im[u]);
                const std::complex<double> got(outR[j], outI[j]);
                err += std::norm(s - got);
                ref += std::norm(s);
            }
        }
        const double rel = std::sqrt(err / ref);
        if (rel > 1e-5)
            std::cerr << "  n=" << n << " rel rms " << rel << std::endl;
        Check(rel <= 1e-5, "1D batched forward matches direct DFT");
    }

    // ------------------------------------------------------------------
    // Round trip: Forward then Inverse is the identity. Covers the
    // conj-trick inverse on both plans.
    // ------------------------------------------------------------------
    void Check1DRoundTrip(int n)
    {
        Batch b(n);
        std::vector<float> tmp(kLanes);
        for (int k = 0; k < n; ++k)
        {
            for (int j = 0; j < kLanes; ++j)
                tmp[j] = Noise(j, k, 3);
            b.re[k] = LoadLane(tmp.data());
            for (int j = 0; j < kLanes; ++j)
                tmp[j] = Noise(j, k, 4);
            b.im[k] = LoadLane(tmp.data());
        }
        const Batch orig = b;

        FFTPlan plan(n);
        plan.Forward(b.re.data(), b.im.data(), b.scratch.data());
        plan.Inverse(b.re.data(), b.im.data(), b.scratch.data());

        double err = 0, ref = 0;
        std::vector<float> a(kLanes), bb(kLanes), c(kLanes), d(kLanes);
        for (int k = 0; k < n; ++k)
        {
            StoreLane(a.data(), orig.re[k]);
            StoreLane(bb.data(), orig.im[k]);
            StoreLane(c.data(), b.re[k]);
            StoreLane(d.data(), b.im[k]);
            for (int j = 0; j < kLanes; ++j)
            {
                err += std::pow(double(a[j]) - double(c[j]), 2) +
                       std::pow(double(bb[j]) - double(d[j]), 2);
                ref += double(a[j]) * a[j] + double(bb[j]) * bb[j];
            }
        }
        const double rel = std::sqrt(err / ref);
        if (rel > 1e-5)
            std::cerr << "  n=" << n << " round trip rel " << rel
                      << std::endl;
        Check(rel <= 1e-5, "1D forward/inverse round trip");
    }

    // ------------------------------------------------------------------
    // 2D forward vs direct double DFT.
    // ------------------------------------------------------------------
    void Check2DForward(int w, int h)
    {
        std::vector<float> re(size_t(w) * h), im(size_t(w) * h);
        for (size_t i = 0; i < re.size(); ++i)
        {
            re[i] = Noise(1, int(i), 5);
            im[i] = Noise(3, int(i), 6);
        }
        const std::vector<float> re0 = re, im0 = im;

        FFT2DPlan plan(w, h);
        plan.Forward(re.data(), im.data());

        double err = 0, ref = 0;
        for (int v = 0; v < h; ++v)
            for (int u = 0; u < w; ++u)
            {
                std::complex<double> s(0.0, 0.0);
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x)
                    {
                        const std::complex<double> z(re0[size_t(y) * w + x],
                                                     im0[size_t(y) * w + x]);
                        s += z * std::polar(
                                 1.0, -2.0 * M_PI *
                                          (double(u * x % w) / double(w) +
                                           double(v * y % h) / double(h)));
                    }
                const std::complex<double> got(re[size_t(v) * w + u],
                                               im[size_t(v) * w + u]);
                err += std::norm(s - got);
                ref += std::norm(s);
            }
        const double rel = std::sqrt(err / ref);
        if (rel > 1e-5)
            std::cerr << "  " << w << "x" << h << " rel rms " << rel
                      << std::endl;
        Check(rel <= 1e-5, "2D forward matches direct DFT");
    }

    // ------------------------------------------------------------------
    // FFT convolution of two real images vs direct linear convolution
    // with the same padding and centered crop.
    // ------------------------------------------------------------------
    void CheckConvolution(int sw, int sh, int kw, int kh)
    {
        std::vector<float> src(size_t(sw) * sh), ker(size_t(kw) * kh);
        for (size_t i = 0; i < src.size(); ++i)
            src[i] = Noise(5, int(i), 7) * 0.5f + 0.5f;
        for (size_t i = 0; i < ker.size(); ++i)
            ker[i] = Noise(7, int(i), 8) * 0.5f + 0.5f;

        const int fw = NextPowerOfTwo(sw + kw - 1);
        const int fh = NextPowerOfTwo(sh + kh - 1);

        // Source in the top-left corner, kernel spectrum pre-computed the
        // same way glare will do it.
        FFT2DPlan plan(fw, fh);
        std::vector<float> sr(size_t(fw) * fh, 0.f), si(size_t(fw) * fh, 0.f);
        std::vector<float> kr(size_t(fw) * fh, 0.f), ki(size_t(fw) * fh, 0.f);
        for (int y = 0; y < sh; ++y)
            for (int x = 0; x < sw; ++x)
                sr[size_t(y) * fw + x] = src[size_t(y) * sw + x];
        for (int y = 0; y < kh; ++y)
            for (int x = 0; x < kw; ++x)
                kr[size_t(y) * fw + x] = ker[size_t(y) * kw + x];

        plan.Forward(sr.data(), si.data());
        plan.Forward(kr.data(), ki.data());
        ComplexMul(sr.data(), si.data(), kr.data(), ki.data(),
                   sr.size());
        plan.Inverse(sr.data(), si.data());

        // Direct linear convolution. The flipped-kernel sum at output x
        // equals lin[x + ox], so the comparison reads FFT bin (x + ox):
        // the centered crop legacy samples as dst(x + kernel/2).
        const int ox = (kw - 1) / 2, oy = (kh - 1) / 2;
        double err = 0, ref = 0;
        for (int y = 0; y < sh; ++y)
            for (int x = 0; x < sw; ++x)
            {
                double s = 0.0;
                for (int ky = 0; ky < kh; ++ky)
                    for (int kx = 0; kx < kw; ++kx)
                    {
                        const int sx = x + ox - kx;
                        const int sy = y + oy - ky;
                        if (sx >= 0 && sx < sw && sy >= 0 && sy < sh)
                            s += double(src[size_t(sy) * sw + sx]) *
                                 double(ker[size_t(ky) * kw + kx]);
                    }
                const double got =
                    double(sr[size_t(y + oy) * fw + size_t(x + ox)]);
                err += (s - got) * (s - got);
                ref += s * s;
            }
        const double rel = std::sqrt(err / ref);
        if (rel > 1e-4)
            std::cerr << "  conv " << sw << "x" << sh << " kw " << kw
                      << " rel " << rel << std::endl;
        Check(rel <= 1e-4, "FFT convolution matches direct convolution");
    }

} // namespace

int main()
{
    std::cout << "fft_check: L=" << kLanes << std::endl;

    for (int n : {2, 4, 8, 16, 32, 64, 128, 256, 512, 1024})
    {
        Check1DForward(n);
        Check1DRoundTrip(n);
    }

    Check2DForward(32, 64);
    Check2DForward(128, 32);
    Check1DRoundTrip(64);

    // Convolution with a kernel whose size is not a power of two.
    CheckConvolution(16, 16, 9, 9);
    CheckConvolution(32, 16, 5, 13);

    if (g_failures)
    {
        std::cerr << g_failures << " failure(s)" << std::endl;
        return 1;
    }
    std::cout << "all fft checks passed" << std::endl;
    return 0;
}
