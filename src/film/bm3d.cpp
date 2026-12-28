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

// BM3D after K. Dabov et al. "Image denoising by sparse 3D transform-domain
// collaborative filtering".

#include "film/bm3d.h"

#include "core/math/dct.h"
#include "core/math/simd_transpose.h"
#include "core/math/vecp.h"
#include "core/paramset.h"

#include <tbb/blocked_range.h>
#include <tbb/blocked_range2d.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <cmath>

namespace lux2
{
    namespace
    {
        constexpr int kPatch = kDCT8;
        constexpr int kArea = kDCT8Area;
        constexpr int kStep = 3;            // reference patch spacing
        constexpr int kRadius = 16;         // search window half size
        constexpr int kMaxHard = 16;        // group size, step 1 (pow2)
        constexpr int kMaxWiener = 32;      // group size, step 2 (pow2)
        constexpr float kLambda = 2.7f;     // hard threshold in sigmas
        constexpr float kTauHard = 4.f;     // match limits, in sigma^2 per
        constexpr float kTauWiener = .65f;  // pixel (reference 2500/400 at 25)
        constexpr int kTile = 48;           // aggregation tile
        constexpr int kNoiseTile = 32;      // noise estimation tile
        constexpr float kMinSigma = 1e-4f;
        constexpr int kLanes = int(PACKET_WIDTH);
        using PatchP = enoki::Packet<float, kPatch>;

        // Same-color tiles are kTile apart and must not overlap.
        static_assert(kTile > 2 * kRadius + kPatch - 2);
        static_assert(kArea % kLanes == 0);

        // D65.
        constexpr float kWhite[3] = {0.95047f, 1.f, 1.08883f};

        // Planes are padded.
        struct Planes
        {
            int w = 0, h = 0, stride = 0;
            std::vector<float> c[3];

            Planes(int w_, int h_) : w(w_), h(h_), stride(w_ + kLanes)
            {
                for (auto &p : c)
                    p.assign(size_t(stride) * size_t(h), 0.f);
            }
        };

        // Noise sigma per tile and channel.
        struct SigmaMap
        {
            int nx = 0, ny = 0;
            std::vector<float> v[3];

            // Bilinear between tile centers, clamped.
            float At(int c, int x, int y) const
            {
                const float fx = std::clamp(
                    (x + .5f) / kNoiseTile - .5f, 0.f, float(nx - 1));
                const float fy = std::clamp(
                    (y + .5f) / kNoiseTile - .5f, 0.f, float(ny - 1));
                const int x0 = int(fx), y0 = int(fy);
                const int x1 = std::min(x0 + 1, nx - 1);
                const int y1 = std::min(y0 + 1, ny - 1);
                const float tx = fx - x0, ty = fy - y0;
                const float *p = v[c].data();
                const float a = p[y0 * nx + x0] * (1 - tx) + p[y0 * nx + x1] * tx;
                const float b = p[y1 * nx + x0] * (1 - tx) + p[y1 * nx + x1] * tx;
                return a * (1 - ty) + b * ty;
            }
            // One row of interpolated sigmas into dst.
            void RowAt(int c, int y, float *dst, int w) const
            {
                const float fy = std::clamp(
                    (y + .5f) / kNoiseTile - .5f, 0.f, float(ny - 1));
                const int y0 = int(fy), y1 = std::min(y0 + 1, ny - 1);
                const float ty = fy - y0;
                const float *p = v[c].data();
                for (int x = 0; x < w; x += kLanes)
                {
                    const FloatP xs = enoki::arange<FloatP>() + FloatP(float(x));
                    const FloatP fx = enoki::clamp(
                        (xs + .5f) / FloatP(float(kNoiseTile)) - .5f, 0.f,
                        FloatP(float(nx - 1)));
                    const FloatP tx = fx - enoki::floor(fx);
                    const Int32P i0 = enoki::floor2int<Int32P>(fx);
                    const Int32P i1 = enoki::min(i0 + 1, Int32P(nx - 1));
                    const FloatP a = enoki::lerp(
                        enoki::gather<FloatP>(p + y0 * nx, i0),
                        enoki::gather<FloatP>(p + y0 * nx, i1), tx);
                    const FloatP b = enoki::lerp(
                        enoki::gather<FloatP>(p + y1 * nx, i0),
                        enoki::gather<FloatP>(p + y1 * nx, i1), tx);
                    enoki::store_unaligned(dst + x, a * (1.f - ty) + b * ty);
                }
            }
        };

        // Sigma from the median absolute diagonal Haar coefficient.
        SigmaMap EstimateNoise(const Planes &img)
        {
            SigmaMap m;
            m.nx = std::max(1, img.w / kNoiseTile);
            m.ny = std::max(1, img.h / kNoiseTile);
            for (int c = 0; c < 3; ++c)
            {
                // Negative marks a tile without enough data.
                std::vector<float> raw(size_t(m.nx) * m.ny, -1.f);
                tbb::parallel_for(0, m.nx * m.ny, [&](int t)
                {
                    const int tx = t % m.nx, ty = t / m.nx;
                    const int x0 = tx * kNoiseTile, y0 = ty * kNoiseTile;
                    // The last tile absorbs the remainder.
                    const int x1 = tx + 1 == m.nx ? img.w : x0 + kNoiseTile;
                    const int y1 = ty + 1 == m.ny ? img.h : y0 + kNoiseTile;
                    std::vector<float> d;
                    d.reserve(size_t(x1 - x0) * (y1 - y0) / 4);
                    for (int y = y0; y + 1 < y1; y += 2)
                    {
                        const float *a = img.c[c].data() + size_t(y) * img.stride;
                        const float *b = a + img.stride;
                        for (int x = x0; x + 1 < x1; x += 2)
                        {
                            const float hh = .5f * std::fabs(a[x] - a[x + 1] -
                                                             b[x] + b[x + 1]);
                            if (hh > 0.f)
                                d.push_back(hh);
                        }
                    }
                    if (d.size() < 16)
                        return;
                    auto mid = d.begin() + d.size() / 2;
                    std::nth_element(d.begin(), mid, d.end());
                    raw[t] = *mid / 0.6745f;
                });

                m.v[c].resize(raw.size());
                for (int ty = 0; ty < m.ny; ++ty)
                    for (int tx = 0; tx < m.nx; ++tx)
                    {
                        float n[9];
                        int k = 0;
                        for (int dy = -1; dy <= 1; ++dy)
                            for (int dx = -1; dx <= 1; ++dx)
                            {
                                const float s =
                                    raw[std::clamp(ty + dy, 0, m.ny - 1) * m.nx +
                                        std::clamp(tx + dx, 0, m.nx - 1)];
                                if (s >= 0.f)
                                    n[k++] = s;
                            }
                        std::nth_element(n, n + k / 2, n + k);
                        m.v[c][ty * m.nx + tx] = k ? n[k / 2] : 0.f;
                    }
            }
            return m;
        }

        // Orthonormal DCT-II matrix and the Kaiser window.
        struct Tables
        {
            alignas(64) float kaiser[kArea];

            Tables()
            {
                // Modified Bessel I0 by its series.
                auto i0 = [](double x)
                {
                    double sum = 1, term = 1;
                    for (int k = 1; k < 20; ++k)
                    {
                        term *= (x * x) / (4.0 * k * k);
                        sum += term;
                    }
                    return sum;
                };
                float win[kPatch];
                for (int n = 0; n < kPatch; ++n)
                {
                    const double r = 2.0 * n / (kPatch - 1) - 1.0;
                    win[n] = float(i0(2.0 * std::sqrt(1 - r * r)) / i0(2.0));
                }
                for (int y = 0; y < kPatch; ++y)
                    for (int x = 0; x < kPatch; ++x)
                        kaiser[y * kPatch + x] = win[y] * win[x];
            }
        };

        // Unnormalized Walsh-Hadamard transform across patches.
        inline void Hadamard(float *g, int n)
        {
            for (int len = 1; len < n; len *= 2)
                for (int i = 0; i < n; i += 2 * len)
                    for (int j = i; j < i + len; ++j)
                    {
                        float *a = g + size_t(j) * kArea;
                        float *b = a + size_t(len) * kArea;
                        for (int k = 0; k < kArea; k += kLanes)
                        {
                            const FloatP x = enoki::load<FloatP>(a + k);
                            const FloatP y = enoki::load<FloatP>(b + k);
                            enoki::store(a + k, x + y);
                            enoki::store(b + k, x - y);
                        }
                    }
        }

        struct Match
        {
            float dist;
            int x, y;
        };

        // maxN patches closest to the one at (rx, ry).
        int FindMatches(const Planes &img, int rx, int ry, const float weight[3],
                        float tau, Match *best, int maxN)
        {
            best[0] = {-1.f, rx, ry};
            int n = 1;
            const int x0 = std::max(rx - kRadius, 0);
            const int x1 = std::min(rx + kRadius, img.w - kPatch);
            const int y0 = std::max(ry - kRadius, 0);
            const int y1 = std::min(ry + kRadius, img.h - kPatch);
            const int s = img.stride;

            // Reference patch rows.
            const float *ref[kPatch][3];
            for (int c = 0; c < 3; ++c)
                for (int r = 0; r < kPatch; ++r)
                    ref[r][c] = img.c[c].data() + size_t(ry + r) * s + rx;

            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; x += kLanes)
                {
                    FloatP dist(0.f);
                    for (int c = 0; c < 3; ++c)
                    {
                        const float *cand = img.c[c].data() + size_t(y) * s + x;
                        FloatP sum(0.f);
                        for (int r = 0; r < kPatch; ++r)
                            for (int k = 0; k < kPatch; ++k)
                            {
                                const FloatP d =
                                    enoki::load_unaligned<FloatP>(
                                        cand + size_t(r) * s + k) -
                                    FloatP(ref[r][c][k]);
                                sum = enoki::fmadd(d, d, sum);
                            }
                        dist = enoki::fmadd(sum, FloatP(weight[c]), dist);
                    }

                    const float limit =
                        n == maxN ? std::min(tau, best[n - 1].dist) : tau;
                    unsigned bits = LaneBits(dist < FloatP(limit));
                    const int left = x1 - x + 1;
                    if (left < kLanes)
                        bits &= (1u << left) - 1u;
                    if (!bits)
                        continue;

                    alignas(64) float d[kLanes];
                    enoki::store(d, dist);
                    for (; bits; bits &= bits - 1)
                    {
                        const int i = __builtin_ctz(bits);
                        if (x + i == rx && y == ry)
                            continue;
                        if (n == maxN && d[i] >= best[n - 1].dist)
                            continue;
                        int j = n < maxN ? n++ : n - 1;
                        for (; best[j - 1].dist > d[i]; --j)
                            best[j] = best[j - 1];
                        best[j] = {d[i], x + i, y};
                    }
                }

            int p = 1;
            while (2 * p <= n)
                p *= 2;
            return p;
        }

        // Weighted estimates of every pixel.
        struct Accum
        {
            Planes num, den;

            Accum(int w, int h) : num(w, h), den(w, h) {}

            void Add(int c, const Match &m, const float *patch,
                     const Tables &t, float weight)
            {
                const size_t o = size_t(m.y) * num.stride + m.x;
                const PatchP w(weight);
                for (int r = 0; r < kPatch; ++r)
                {
                    float *pn = num.c[c].data() + o + size_t(r) * num.stride;
                    float *pd = den.c[c].data() + o + size_t(r) * num.stride;
                    const PatchP wk =
                        w * enoki::load_unaligned<PatchP>(t.kaiser + r * kPatch);
                    enoki::store_unaligned(
                        pn, enoki::fmadd(wk,
                                         enoki::load_unaligned<PatchP>(
                                             patch + r * kPatch),
                                         enoki::load_unaligned<PatchP>(pn)));
                    enoki::store_unaligned(pd,
                                           wk + enoki::load_unaligned<PatchP>(pd));
                }
            }
        };

        // Hard threshold the 3D spectrum.
        float ShrinkHard(float *g, int n, float sigma)
        {
            Hadamard(g, n);
            const float dc = g[0];
            const FloatP thr(kLambda * sigma * std::sqrt(float(n)));
            int kept = 0;
            for (int k = 0; k < n * kArea; k += kLanes)
            {
                const FloatP v = enoki::load<FloatP>(g + k);
                const MaskP keep = enoki::abs(v) > thr;
                kept += enoki::count(keep);
                enoki::store(g + k, enoki::select(keep, v, FloatP(0.f)));
            }
            g[0] = dc;
            Hadamard(g, n);
            const FloatP inv(1.f / float(n));
            for (int k = 0; k < n * kArea; k += kLanes)
                enoki::store(g + k, enoki::load<FloatP>(g + k) * inv);
            return 1.f / (sigma * sigma * float(std::max(kept, 1)));
        }

        // Empirical Wiener filter of g.
        float ShrinkWiener(float *g, float *basic, int n, float sigma)
        {
            Hadamard(g, n);
            Hadamard(basic, n);
            const float dc = g[0];
            const FloatP noise(sigma * sigma * float(n));
            FloatP energy(0.f);
            for (int k = 0; k < n * kArea; k += kLanes)
            {
                const FloatP b = enoki::load<FloatP>(basic + k);
                const FloatP p = b * b;
                const FloatP w = p / (p + noise);
                energy = enoki::fmadd(w, w, energy);
                enoki::store(g + k, enoki::load<FloatP>(g + k) * w);
            }
            g[0] = dc;
            Hadamard(g, n);
            const FloatP inv(1.f / float(n));
            for (int k = 0; k < n * kArea; k += kLanes)
                enoki::store(g + k, enoki::load<FloatP>(g + k) * inv);
            return 1.f / (sigma * sigma * std::max(enoki::hsum(energy), 1.f));
        }

        void FilterReference(const Planes &noisy, const Planes *basic,
                             const SigmaMap &noise, const DCT8 &dct, const Tables &tables,
                             float strength, int rx, int ry, Accum &acc)
        {
            float sigma[3], weight[3];
            float maxSigma = kMinSigma;
            for (int c = 0; c < 3; ++c)
            {
                sigma[c] = std::max(strength * noise.At(c, rx + kPatch / 2,
                                                        ry + kPatch / 2),
                                    kMinSigma);
                maxSigma = std::max(maxSigma, sigma[c]);
            }
            for (int c = 0; c < 3; ++c)
            {
                // Floor so that a clean luma does not reject
                // every smooth shading match.
                const float s = std::max(sigma[c], .25f * maxSigma);
                weight[c] = 1.f / (s * s * float(3 * kArea));
            }

            const bool wiener = basic != nullptr;
            Match match[kMaxWiener];
            const int n = FindMatches(
                wiener ? *basic : noisy, rx, ry, weight,
                wiener ? kTauWiener : kTauHard, match,
                wiener ? kMaxWiener : kMaxHard);

            alignas(64) float g[kMaxWiener * kArea];
            alignas(64) float b[kMaxWiener * kArea];
            for (int c = 0; c < 3; ++c)
            {
                const float *noisyPlane = noisy.c[c].data();
                ForwardGroup(dct, noisyPlane, noisy.stride,
                             [&](int i)
                             {
                                 return noisyPlane +
                                        size_t(match[i].y) * noisy.stride +
                                        match[i].x;
                             },
                             n, g);
                if (wiener)
                {
                    const float *basicPlane = basic->c[c].data();
                    ForwardGroup(dct, basicPlane, basic->stride,
                                 [&](int i)
                                 {
                                     return basicPlane +
                                            size_t(match[i].y) * basic->stride +
                                            match[i].x;
                                 },
                                 n, b);
                }
                const float w = wiener ? ShrinkWiener(g, b, n, sigma[c])
                                       : ShrinkHard(g, n, sigma[c]);
                InverseGroup(dct, g, n);
                for (int i = 0; i < n; ++i)
                    acc.Add(c, match[i], g + i * kArea, tables, w);
            }
        }

        std::vector<int> ReferencePositions(int size)
        {
            std::vector<int> p;
            for (int i = 0; i < size - kPatch; i += kStep)
                p.push_back(i);
            p.push_back(size - kPatch);
            return p;
        }

        // One BM3D step.
        Planes RunStep(const Planes &noisy, const Planes *basic,
                       const SigmaMap &noise, const DCT8 &dct, const Tables &tables,
                       float strength)
        {
            const int w = noisy.w, h = noisy.h;
            const std::vector<int> xs = ReferencePositions(w);
            const std::vector<int> ys = ReferencePositions(h);
            const int tilesX = (xs.back() + kTile) / kTile;
            const int tilesY = (ys.back() + kTile) / kTile;
            Accum acc(w, h);

            // Four color passes over the tiles.
            for (int colour = 0; colour < 4; ++colour)
            {
                const int cx = colour & 1, cy = colour >> 1;
                const int nx = (tilesX - cx + 1) / 2;
                const int ny = (tilesY - cy + 1) / 2;
                tbb::parallel_for(
                    tbb::blocked_range2d<int>(0, ny, 0, nx),
                    [&](const tbb::blocked_range2d<int> &r)
                    {
                        for (int j = r.rows().begin(); j != r.rows().end(); ++j)
                            for (int i = r.cols().begin();
                                 i != r.cols().end(); ++i)
                            {
                                const int ox = (2 * i + cx) * kTile;
                                const int oy = (2 * j + cy) * kTile;
                                auto yi = std::lower_bound(ys.begin(),
                                                           ys.end(), oy);
                                for (; yi != ys.end() && *yi < oy + kTile; ++yi)
                                {
                                    auto xi = std::lower_bound(xs.begin(),
                                                               xs.end(), ox);
                                    for (; xi != xs.end() && *xi < ox + kTile;
                                         ++xi)
                                        FilterReference(noisy, basic, noise, dct,
                                                        tables, strength, *xi,
                                                        *yi, acc);
                                }
                            }
                    });
            }

            // Every pixel is inside some reference patch, so den > 0.
            Planes out(w, h);
            tbb::parallel_for(0, h, [&](int y)
            {
                for (int c = 0; c < 3; ++c)
                {
                    const size_t o = size_t(y) * out.stride;
                    for (int x = 0; x < w; ++x)
                        out.c[c][o + x] =
                            acc.num.c[c][o + x] / acc.den.c[c][o + x];
                }
            });
            return out;
        }
    } // namespace

    void BM3DEffect::ApplyXYZ(std::vector<XYZColor> &xyz,
                              const FilmEffectContext &ctx)
    {
        const int w = ctx.xCount, h = ctx.yCount;
        if (!m_enabled || !(m_strength > 0.f) || w < kPatch || h < kPatch)
            return;

        auto same = [](const XYZColor &a, const XYZColor &b)
        { return a[0] == b[0] && a[1] == b[1] && a[2] == b[2]; };
        if (w == m_cacheW && h == m_cacheH && m_strength == m_cacheStrength &&
            std::equal(xyz.begin(), xyz.end(), m_in.begin(), m_in.end(), same))
        {
            xyz = m_out;
            return;
        }
        m_in = xyz;

        // Square root of each white scaled channel.
        Planes img(w, h);
        // XYZColor may be padded, so take the stride from the type.
        static_assert(sizeof(XYZColor) % sizeof(float) == 0);
        constexpr size_t kXYZStride = sizeof(XYZColor) / sizeof(float);
        const float *xyzF = reinterpret_cast<const float *>(xyz.data());
        tbb::parallel_for(0, h, [&](int y)
        {
            const size_t o = size_t(y) * img.stride;
            int x = 0;
            for (; x + kLanes <= w; x += kLanes)
            {
                const Int32P idx = Int32P(x) + enoki::arange<Int32P>();
                for (int c = 0; c < 3; ++c)
                {
                    const FloatP v =
                        enoki::gather<FloatP, sizeof(XYZColor), false>(
                            xyzF + kXYZStride * size_t(y) * w + c, idx) /
                        FloatP(kWhite[c]);
                    enoki::store_unaligned(
                        img.c[c].data() + o + x,
                        enoki::select(enoki::isfinite(v) && (v > FloatP(0.f)),
                                      enoki::sqrt(v), FloatP(0.f)));
                }
            }
            for (; x < w; ++x)
                for (int c = 0; c < 3; ++c)
                {
                    const float v = xyz[size_t(y) * w + x][c] / kWhite[c];
                    img.c[c][o + x] =
                        std::isfinite(v) && v > 0.f ? std::sqrt(v) : 0.f;
                }
        });
        // Needed to undo the bias of the square root.
        const SigmaMap rootNoise = EstimateNoise(img);

        // To (luma, X - Y, Z - Y).
        tbb::parallel_for(0, h, [&](int y)
        {
            const size_t o = size_t(y) * img.stride;
            int x = 0;
            for (; x + kLanes <= w; x += kLanes)
            {
                const FloatP Y =
                    enoki::load_unaligned<FloatP>(img.c[1].data() + o + x);
                enoki::store_unaligned(img.c[0].data() + o + x,
                             enoki::load_unaligned<FloatP>(img.c[0].data() + o + x) - Y);
                enoki::store_unaligned(img.c[2].data() + o + x,
                             enoki::load_unaligned<FloatP>(img.c[2].data() + o + x) - Y);
            }
            for (; x < w; ++x)
            {
                img.c[0][o + x] -= img.c[1][o + x];
                img.c[2][o + x] -= img.c[1][o + x];
            }
        });
        std::swap(img.c[0], img.c[1]);
        const SigmaMap noise = EstimateNoise(img);

        static const DCT8 kDct;
        static const Tables kWin;
        const Planes basic = RunStep(img, nullptr, noise, kDct, kWin, m_strength);
        const Planes den = RunStep(img, &basic, noise, kDct, kWin, m_strength);

        // Back to XYZ. E[v] = E[sqrt v]^2 + Var(sqrt v).
        tbb::parallel_for(0, h, [&](int y)
        {
            // Interpolated sigma per channel for this row.
            std::vector<float> sbuf(size_t(3) * (w + kLanes));
            for (int c = 0; c < 3; ++c)
                rootNoise.RowAt(c, y, sbuf.data() + size_t(c) * (w + kLanes), w);

            float *xyzF = reinterpret_cast<float *>(xyz.data());
            const size_t o = size_t(y) * den.stride;
            int x = 0;
            for (; x + kLanes <= w; x += kLanes)
            {
                const Int32P idx = Int32P(x) + enoki::arange<Int32P>();
                const FloatP luma = enoki::load_unaligned<FloatP>(den.c[0].data() + o + x);
                const FloatP root[3] = {enoki::load_unaligned<FloatP>(den.c[1].data() + o + x) +
                                            luma,
                                        luma,
                                        enoki::load_unaligned<FloatP>(den.c[2].data() + o + x) +
                                            luma};
                for (int c = 0; c < 3; ++c)
                {
                    const FloatP r =
                        enoki::max(root[c], FloatP(0.f));
                    const FloatP s = enoki::load_unaligned<FloatP>(
                        sbuf.data() + size_t(c) * (w + kLanes) + x);
                    // Capped by the signal, so black stays black.
                    enoki::scatter<sizeof(XYZColor), false>(
                        xyzF + kXYZStride * size_t(y) * w + c,
                        (r * r + enoki::min(s * s, r * r)) * FloatP(kWhite[c]),
                        idx);
                }
            }
            for (; x < w; ++x)
            {
                const size_t i = size_t(y) * den.stride + x;
                const float luma = den.c[0][i];
                const float root[3] = {den.c[1][i] + luma, luma,
                                       den.c[2][i] + luma};
                float out[3];
                for (int c = 0; c < 3; ++c)
                {
                    const float s = rootNoise.At(c, x, y);
                    const float r = std::max(root[c], 0.f);
                    // Capped by the signal, so black stays black.
                    out[c] = (r * r + std::min(s * s, r * r)) * kWhite[c];
                }
                xyz[size_t(y) * w + x] = XYZColor(out[0], out[1], out[2]);
            }
        });

        m_out = xyz;
        m_cacheW = w;
        m_cacheH = h;
        m_cacheStrength = m_strength;
    }

    void BM3DEffect::SetParameterValue(luxComponentParameters param,
                                       double value)
    {
        switch (param)
        {
        case LUX_FILM_BM3D_ENABLED:
            m_enabled = value != 0.0;
            break;
        case LUX_FILM_BM3D_STRENGTH:
            m_strength = float(value);
            break;
        default:
            break;
        }
    }

    bool BM3DEffect::TryGetParameterValue(luxComponentParameters param,
                                          double &out) const
    {
        switch (param)
        {
        case LUX_FILM_BM3D_ENABLED:
            out = m_enabled ? 1.0 : 0.0;
            return true;
        case LUX_FILM_BM3D_STRENGTH:
            out = m_strength;
            return true;
        default:
            return false;
        }
    }

    std::unique_ptr<FilmEffect> BM3DEffect::CreateFilmEffect(const ParamSet &ps)
    {
        // Instantiated even when disabled so runtime enable works.
        return std::make_unique<BM3DEffect>(
            ps.FindOneBool("bm3d_enabled", false),
            ps.FindOneFloat("bm3d_strength", 1.f));
    }

    LUX2_REGISTER_FILM_EFFECT(BM3DEffect, "bm3d");

} // namespace lux2
