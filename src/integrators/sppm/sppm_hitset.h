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

// Eye workers append hitpoints to a RecordPool in arbitrary order. HitSet
// turns that pool into:
//    fat[s]            the full record (Hp 128 B or Hv 32 B) in slot order.
//    sx sy sz sr2[s]   position and radius^2, a 16-hitpoint block is four
//                      plain vector loads.
//    snx sny snz[s]    hitpoint normal, only when plane rejection is on.
//    pix[s]            pixel the hitpoint belongs to.
//    acc[s]            photon sum written by the gather.
//    slotOfPix[pix]    inverse map consumed by the update sweep.
// Slot order is the Morton order of the hitpoint position.

#ifndef LUX2_INTEGRATORS_SPPM_HITSET_H
#define LUX2_INTEGRATORS_SPPM_HITSET_H

#include "integrators/sppm/sppm_logs.h"
#include "integrators/sppm/sppm_basic.h"

#include "core/memory/par_buffer.h"
#include "core/memory/record_pool.h"
#include "core/parallel/parallel_util.h"
#include "core/spatial/radix_sort.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>

namespace lux2
{
    namespace sppm
    {
        namespace hitset_detail
        {
            inline uint32_t Spread10(uint32_t v)
            {
                v &= 0x3FFu;
                v = (v | (v << 16)) & 0x030000FFu;
                v = (v | (v << 8)) & 0x0300F00Fu;
                v = (v | (v << 4)) & 0x030C30C3u;
                v = (v | (v << 2)) & 0x09249249u;
                return v;
            }
            inline float AsFloat(uint32_t w)
            {
                float f;
                std::memcpy(&f, &w, 4);
                return f;
            }
        } // namespace hitset_detail

        class HitSet
        {
        public:
            struct BuildArgs
            {
                const RecordPool *pool = nullptr;   // fat records + 1 word side (pixel)
                uint64_t count = 0;
                Box box;                            // bbox of the hitpoint positions
                int ngWord = -1;                    // word of ng in the fat record, -1 = none
                bool wantNormals = false;
            };

            uint32_t Size() const { return m_n; }
            uint32_t Words() const { return m_words; }
            const uint32_t *Fat() const { return m_fat.data(); }
            const float *X() const { return m_sx.data(); }
            const float *Y() const { return m_sy.data(); }
            const float *Z() const { return m_sz.data(); }
            const float *R2() const { return m_sr2.data(); }
            const float *Nx() const { return m_snx.data(); }
            const float *Ny() const { return m_sny.data(); }
            const float *Nz() const { return m_snz.data(); }
            const uint32_t *Pix() const { return m_pix.data(); }
            DepRec *Acc() { return m_acc.data(); }
            const DepRec *Acc() const { return m_acc.data(); }
            float MaxR2() const { return m_maxR2; }
            uint32_t Blocks() const
            {
                return (m_n + uint32_t(SimdLanes) - 1u) / uint32_t(SimdLanes);
            }

            // getR2(pix) -> radius^2 of that pixel's hitpoint this pass.
            template <class GetR2>
            void Build(const BuildArgs &a, uint32_t *slotOfPix, GetR2 &&getR2)
            {
                using namespace hitset_detail;
                m_n = uint32_t(a.count);
                m_words = a.pool ? a.pool->Words() : 0;
                m_maxR2 = 0.f;
                if (m_n == 0)
                    return;
                const RecordPool &pool = *a.pool;
                const uint32_t words = m_words;
                const uint32_t nSegs = pool.SegCount();
                const uint32_t *fatSrc = pool.Base();
                const uint32_t *pixSrc = pool.SideBase();

                // Morton frame.
                float ext = 0.f;
                for (int k = 0; k < 3; ++k)
                    ext = std::max(ext, a.box.hi[k] - a.box.lo[k]);
                const float scale = ext > 0.f ? 1023.f / ext : 0.f;
                const float lo0 = a.box.lo[0], lo1 = a.box.lo[1], lo2 = a.box.lo[2];

                m_segOff.Reserve(std::size_t(nSegs) + 1u);
                {
                    uint32_t run = 0;
                    for (uint32_t s = 0; s < nSegs; ++s)
                    {
                        m_segOff[s] = run;
                        run += pool.SegFill(s);
                    }
                    m_segOff[nSegs] = run;
                }
                m_pairsA.Reserve(m_n);
                m_pairsB.Reserve(m_n);
                uint64_t *pairsA = m_pairsA.data();

                // 1. Morton keys.
                ParallelDynamic(
                    nSegs, 2,
                    [&](uint32_t, uint64_t s0, uint64_t s1)
                    {
                        for (uint64_t s = s0; s != s1; ++s)
                        {
                            const uint32_t fill = pool.SegFill(uint32_t(s));
                            const uint32_t id0 = uint32_t(s) << kSegLog2;
                            uint64_t *out = pairsA + m_segOff[s];
                            for (uint32_t i = 0; i < fill; ++i)
                            {
                                const uint32_t *r =
                                    fatSrc + std::size_t(id0 + i) * words;
                                auto q = [&](uint32_t w, float lo)
                                {
                                    const float t = (AsFloat(w) - lo) * scale;
                                    return uint32_t(std::clamp(t, 0.f, 1023.f));
                                };
                                const uint32_t key =
                                    Spread10(q(r[0], lo0)) |
                                    (Spread10(q(r[1], lo1)) << 1) |
                                    (Spread10(q(r[2], lo2)) << 2);
                                out[i] = (uint64_t(key) << 32) | (id0 + i);
                            }
                        }
                    });

                // 2. Sort.
                const uint64_t *sorted =
                    RadixSortByKey(pairsA, m_pairsB.data(), m_n, 30);

                // 3. Permute into slot order.
                const uint32_t pad = uint32_t(SimdLanes);
                m_fat.Reserve(std::size_t(m_n) * words);
                m_sx.Reserve(m_n + pad);
                m_sy.Reserve(m_n + pad);
                m_sz.Reserve(m_n + pad);
                m_sr2.Reserve(m_n + pad);
                m_pix.Reserve(m_n + pad);
                m_acc.Reserve(m_n + pad);
                const bool normals = a.wantNormals && a.ngWord >= 0;
                if (normals)
                {
                    m_snx.Reserve(m_n + pad);
                    m_sny.Reserve(m_n + pad);
                    m_snz.Reserve(m_n + pad);
                }
                std::unique_ptr<Padded<float>[]> wmax(
                    new Padded<float>[WorkerCount()]);
                for (uint32_t w = 0; w < WorkerCount(); ++w)
                    wmax[w].v = 0.f;

                uint32_t *fat = m_fat.data();
                const int ngw = a.ngWord;
                ParallelChunks(
                    m_n, 1u << 12,
                    [&](uint32_t w, uint64_t b, uint64_t e)
                    {
                        constexpr uint64_t kAhead = 8;
                        float mx = wmax[w].v;
                        for (uint64_t s = b; s != e; ++s)
                        {
                            if (s + kAhead < e)
                            {
                                const uint32_t pid = uint32_t(sorted[s + kAhead]);
                                const char *pr = reinterpret_cast<const char *>(
                                    fatSrc + std::size_t(pid) * words);
                                for (uint32_t o = 0; o < words * 4u; o += 64u)
                                    _mm_prefetch(pr + o, _MM_HINT_T0);
                                _mm_prefetch(
                                    reinterpret_cast<const char *>(pixSrc + pid),
                                    _MM_HINT_T0);
                            }
                            const uint32_t id = uint32_t(sorted[s]);
                            const uint32_t *r = fatSrc + std::size_t(id) * words;
                            std::memcpy(fat + std::size_t(s) * words, r,
                                        words * sizeof(uint32_t));
                            const uint32_t px = pixSrc[id];
                            m_pix[s] = px;
                            m_sx[s] = AsFloat(r[0]);
                            m_sy[s] = AsFloat(r[1]);
                            m_sz[s] = AsFloat(r[2]);
                            // Same rounding as the sphere test the radius
                            // was always used R = sqrt(R2), test R*R.
                            const float R = std::sqrt(getR2(px));
                            const float r2 = R * R;
                            m_sr2[s] = r2;
                            mx = std::max(mx, r2);
                            if (normals)
                            {
                                m_snx[s] = AsFloat(r[ngw + 0]);
                                m_sny[s] = AsFloat(r[ngw + 1]);
                                m_snz[s] = AsFloat(r[ngw + 2]);
                            }
                            slotOfPix[px] = uint32_t(s);
                        }
                        wmax[w].v = mx;
                    });
                for (uint32_t w = 0; w < WorkerCount(); ++w)
                    m_maxR2 = std::max(m_maxR2, wmax[w].v);

                // Tail lanes of the last block never match anything.
                for (uint32_t i = 0; i < pad; ++i)
                {
                    const uint32_t s = m_n + i;
                    m_sx[s] = m_sy[s] = m_sz[s] = 0.f;
                    m_sr2[s] = -1.f;
                    m_pix[s] = INVALID_HP;
                    if (normals)
                        m_snx[s] = m_sny[s] = m_snz[s] = 0.f;
                    m_acc[s] = DepRec{0.f, 0.f, 0.f, 0u};
                }
            }

        private:
            uint32_t m_n = 0;
            uint32_t m_words = 0;
            float m_maxR2 = 0.f;
            ParBuffer<uint64_t> m_pairsA, m_pairsB;
            ParBuffer<uint32_t> m_segOff;
            ParBuffer<uint32_t> m_fat, m_pix;
            ParBuffer<float> m_sx, m_sy, m_sz, m_sr2, m_snx, m_sny, m_snz;
            ParBuffer<DepRec> m_acc;
        };

    } // namespace sppm
} // namespace lux2

#endif // LUX2_INTEGRATORS_SPPM_HITSET_H
