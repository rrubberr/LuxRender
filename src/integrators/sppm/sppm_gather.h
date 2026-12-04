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

// Hitpoint photon gather:
//    - For a block of up to SimdLanes consecutive Morton slots, lanes are
//      hitpoints. The kernel walks the photon-grid cells that the block's padded
//      AABB overlaps and tests it against all lanes at once,
//    - Lanes that pass the distance test are queued as (lane, photon) pairs.
//      When a full packet of pairs is queued it is evaluated
// Policy requirements:
//      static constexpr uint32_t kWords;     // words of the fat record
//      FloatP cieX, cieY, cieZ;              // spectrum -> XYZ weights
//      void Eval(const SimdVec hf[kWords],   // hitpoint fields, by pair lane
//             const SimdVec pf[8],        // photon vertex (p wi phi pad)
//             const MaskP &ok, MaskP &good, FloatP &s) const;

#ifndef LUX2_INTEGRATORS_SPPM_GATHER_H
#define LUX2_INTEGRATORS_SPPM_GATHER_H

#include "integrators/sppm/sppm_basic.h"
#include "integrators/sppm/sppm_hitset.h"

#include "core/math/math.h"
#include "core/math/simd_transpose.h"
#include "core/math/vecp.h"
#include "core/spatial/hash_grid_debug.h"
#include "core/spatial/point_grid.h"

#include <enoki/array.h>

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace lux2
{
    namespace sppm
    {
        inline constexpr int kMaxBlockCells = 64;

        template <class Policy>
        class GatherKernel
        {
        public:
            struct Config
            {
                const PointGrid *grid = nullptr;
                HitSet *hits = nullptr;
                const Policy *policy = nullptr;
                float planeTol = 0.f;    // > 0 needs HitSet normals
                bool accumulate = false; // add into acc instead of overwrite
            };

            explicit GatherKernel(const Config &c) : m_c(c) {}

            // Blocks [b0, b1) of the hit set.
            void Run(uint32_t b0, uint32_t b1) const
            {
                Scratch sc;
                for (uint32_t b = b0; b != b1; ++b)
                    Block(b * uint32_t(SimdLanes), sc);
            }

        private:
            static constexpr uint32_t W = uint32_t(SimdLanes);

            struct Queue
            {
                alignas(64) uint32_t lane[3 * SimdLanes];
                alignas(64) uint32_t rec[3 * SimdLanes];
                uint32_t n = 0;
            };

            struct Scratch
            {
                Queue q;
                float ax[SimdLanes], ay[SimdLanes], az[SimdLanes];
                uint32_t ac[SimdLanes];
            };

            struct Regs
            {
                FloatP x, y, z, r2, nx, ny, nz;
            };

            const Config &m_c;

            void Block(uint32_t base, Scratch &sc) const
            {
                const HitSet &hs = *m_c.hits;
                const UInt32P lane = enoki::arange<UInt32P>();
                const MaskP ok = (UInt32P(base) + lane) < UInt32P(hs.Size());
                if (!any(ok))
                    return;

                Regs r;
                r.x = enoki::load_unaligned<FloatP>(hs.X() + base);
                r.y = enoki::load_unaligned<FloatP>(hs.Y() + base);
                r.z = enoki::load_unaligned<FloatP>(hs.Z() + base);
                r.r2 = enoki::load_unaligned<FloatP>(hs.R2() + base);
                if (m_c.planeTol > 0.f)
                {
                    r.nx = enoki::load_unaligned<FloatP>(hs.Nx() + base);
                    r.ny = enoki::load_unaligned<FloatP>(hs.Ny() + base);
                    r.nz = enoki::load_unaligned<FloatP>(hs.Nz() + base);
                }
                for (uint32_t l = 0; l < W; ++l)
                {
                    sc.ax[l] = sc.ay[l] = sc.az[l] = 0.f;
                    sc.ac[l] = 0u;
                }
                sc.q.n = 0;

                Process(ok && r.r2 > FloatP(0.f), r, base, sc);
                while (sc.q.n)
                    Drain(std::min(sc.q.n, W), base, sc);

                DepRec *acc = m_c.hits->Acc();
                const uint32_t cnt = std::min(W, hs.Size() - base);
                for (uint32_t l = 0; l < cnt; ++l)
                {
                    DepRec &d = acc[base + l];
                    if (m_c.accumulate)
                    {
                        d.x += sc.ax[l];
                        d.y += sc.ay[l];
                        d.z += sc.az[l];
                        d.c += sc.ac[l];
                    }
                    else
                        d = DepRec{sc.ax[l], sc.ay[l], sc.az[l], sc.ac[l]};
                }
            }

            static MaskP MaskFromBits(unsigned bits)
            {
                const UInt32P lane = enoki::arange<UInt32P>();
                return enoki::neq(UInt32P(bits) & (UInt32P(1u) << lane),
                                  UInt32P(0u));
            }

            void Process(const MaskP &m, const Regs &r, uint32_t base,
                         Scratch &sc) const
            {
                if (none(m))
                    return;
                const PointGrid &g = *m_c.grid;

                // Padded AABB of the active lanes.
                const float inf = std::numeric_limits<float>::infinity();
                float lo[3], hi[3];
                lo[0] = enoki::hmin(select(m, r.x, FloatP(inf)));
                lo[1] = enoki::hmin(select(m, r.y, FloatP(inf)));
                lo[2] = enoki::hmin(select(m, r.z, FloatP(inf)));
                hi[0] = enoki::hmax(select(m, r.x, FloatP(-inf)));
                hi[1] = enoki::hmax(select(m, r.y, FloatP(-inf)));
                hi[2] = enoki::hmax(select(m, r.z, FloatP(-inf)));
                const float maxR =
                    std::sqrt(enoki::hmax(select(m, r.r2, FloatP(0.f))));
                const float pad =
                    maxR * (1.f + 4.f * std::numeric_limits<float>::epsilon()) +
                    EPS_DENOM;

                int c0[3], c1[3];
                long cells = 1;
                for (int k = 0; k < 3; ++k)
                {
                    const float blo = std::max(lo[k] - pad, g.Min()[k]);
                    const float bhi = std::min(hi[k] + pad, g.Max()[k]);
                    if (blo > bhi)
                        return; // block is entirely outside the photons
                    c0[k] = g.CellOf(blo, k);
                    c1[k] = g.CellOf(bhi, k);
                    cells *= long(c1[k] - c0[k] + 1);
                }

                const unsigned bits = LaneBits(m);
                if (cells > kMaxBlockCells && __builtin_popcount(bits) > 1)
                {
                    // Split the set lanes in two.
                    unsigned lowBits = 0;
                    int take = __builtin_popcount(bits) / 2;
                    for (unsigned b = bits; take > 0; b &= b - 1u, --take)
                        lowBits |= 1u << __builtin_ctz(b);
                    Process(m && MaskFromBits(lowBits), r, base, sc);
                    Process(m && MaskFromBits(bits & ~lowBits), r, base, sc);
                    return;
                }

                // Distinct hash slots of the overlapped cells
                uint32_t slots[kMaxBlockCells];
                int ns = 0;
                const uint32_t *cs = g.CellStart();
                for (int iz = c0[2]; iz <= c1[2]; ++iz)
                    for (int iy = c0[1]; iy <= c1[1]; ++iy)
                        for (int ix = c0[0]; ix <= c1[0]; ++ix)
                        {
                            const uint32_t h = g.SlotOfCell(ix, iy, iz);
                            bool dup = false;
                            for (int j = 0; j < ns; ++j)
                                dup |= (slots[j] == h);
                            if (!dup && ns < kMaxBlockCells)
                            {
                                slots[ns++] = h;
                                _mm_prefetch(
                                    reinterpret_cast<const char *>(cs + h),
                                    _MM_HINT_T0);
                            }
                        }

                const uint32_t *payload = g.Payload();
                const bool plane = m_c.planeTol > 0.f;
                const FloatP tol2(m_c.planeTol * m_c.planeTol);
                const UInt32P lane = enoki::arange<UInt32P>();
                const uint32_t nActive = uint32_t(__builtin_popcount(bits));

                for (int j = 0; j < ns; ++j)
                {
                    const uint32_t i0 = cs[slots[j]];
                    const uint32_t i1 = cs[slots[j] + 1];
                    for (uint32_t i = i0; i < i1; ++i)
                    {
                        SppmPhotonWalkStep(nActive);
                        const uint32_t *p = payload + std::size_t(i) * 8u;
                        const FloatP dx = r.x - FloatP(AsFloat(p[0]));
                        const FloatP dy = r.y - FloatP(AsFloat(p[1]));
                        const FloatP dz = r.z - FloatP(AsFloat(p[2]));
                        MaskP hit =
                            m && (dx * dx + dy * dy + dz * dz <= r.r2);
                        if (plane && any(hit))
                        {
                            const FloatP nd = r.nx * dx + r.ny * dy + r.nz * dz;
                            hit = hit && (nd * nd <= tol2 * r.r2);
                        }
                        if (any(hit))
                        {
                            SppmPhotonVisit(
                                uint32_t(__builtin_popcount(LaneBits(hit))));
                            Push(sc.q, hit, lane, UInt32P(i));
                            while (sc.q.n >= W)
                                Drain(W, base, sc);
                        }
                    }
                }
            }

            static float AsFloat(uint32_t w)
            {
                float f;
                std::memcpy(&f, &w, 4);
                return f;
            }

            static void Push(Queue &q, const MaskP &hit, const UInt32P &l,
                             const UInt32P &r)
            {
                uint32_t *pl = q.lane + q.n; // compress() advances the pointer
                uint32_t *pr = q.rec + q.n;
                const std::size_t c = enoki::compress(pl, l, hit);
                enoki::compress(pr, r, hit);
                q.n += uint32_t(c);
            }

            // Evaluate the first k queued pairs (k <= W) and fold them into
            // the accumulator.
            void Drain(uint32_t k, uint32_t base, Scratch &sc) const
            {
                Queue &q = sc.q;
                const UInt32P lane = enoki::arange<UInt32P>();
                const MaskP a = lane < UInt32P(k);
                const UInt32P pl = enoki::load_unaligned<UInt32P>(q.lane);
                const UInt32P pr = enoki::load_unaligned<UInt32P>(q.rec);
                const UInt32P pslot = UInt32P(base) + pl;

                alignas(64) SimdVec hf[Policy::kWords];
                alignas(64) SimdVec pf[PointGrid::kWords];
                LoadRecords<int(Policy::kWords)>(
                    hf, m_c.hits->Fat(), reinterpret_cast<const uint32_t *>(&pslot),
                    LaneBits(a));
                LoadRecords<int(PointGrid::kWords)>(
                    pf, m_c.grid->Payload(), reinterpret_cast<const uint32_t *>(&pr),
                    LaneBits(a));

                MaskP good(false);
                FloatP s(0.f);
                m_c.policy->Eval(hf, pf, a, good, s);
                good = good && a;
                SppmPhotonAccept(uint32_t(__builtin_popcount(LaneBits(good))));

                alignas(64) float xa[SimdLanes], ya[SimdLanes], za[SimdLanes];
                enoki::store_unaligned(xa, m_c.policy->cieX * s);
                enoki::store_unaligned(ya, m_c.policy->cieY * s);
                enoki::store_unaligned(za, m_c.policy->cieZ * s);
                for (unsigned b = LaneBits(good); b; b &= b - 1u)
                {
                    const unsigned i = unsigned(__builtin_ctz(b));
                    const uint32_t L = q.lane[i];
                    sc.ax[L] += xa[i];
                    sc.ay[L] += ya[i];
                    sc.az[L] += za[i];
                    sc.ac[L] += 1u;
                }

                // Slide the remainder down.
                const uint32_t rest = q.n - k;
                for (uint32_t i = 0; i < rest; ++i)
                {
                    q.lane[i] = q.lane[k + i];
                    q.rec[i] = q.rec[k + i];
                }
                q.n = rest;
            }
        };

    } // namespace sppm
} // namespace lux2

#endif // LUX2_INTEGRATORS_SPPM_GATHER_H
