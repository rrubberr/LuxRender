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
inline uint32_t
Spread10(uint32_t v)
{
    v &= 0x3FFu;
    v = (v | (v << 16)) & 0x030000FFu;
    v = (v | (v << 8)) & 0x0300F00Fu;
    v = (v | (v << 4)) & 0x030C30C3u;
    v = (v | (v << 2)) & 0x09249249u;
    return v;
}
inline float
AsFloat(uint32_t w)
{
    return enoki::reinterpret_array<float>(w);
}
} // namespace hitset_detail

class HitSet
{
  public:
    struct BuildArgs
    {
        const RecordPool *pool = nullptr; // fat records + 1 word side (pixel)
        uint64_t count = 0;
        Box box;         // bbox of the hitpoint positions
        int ngWord = -1; // word of ng in the fat record, -1 = none
        bool wantNormals = false;
    };

    uint32_t
    Size() const
    {
        return count_;
    }
    uint32_t
    Words() const
    {
        return words_;
    }
    const uint32_t *
    Fat() const
    {
        return fat_.data();
    }
    const float *
    X() const
    {
        return sx_.data();
    }
    const float *
    Y() const
    {
        return sy_.data();
    }
    const float *
    Z() const
    {
        return sz_.data();
    }
    const float *
    R2() const
    {
        return sr2_.data();
    }
    const float *
    Nx() const
    {
        return snx_.data();
    }
    const float *
    Ny() const
    {
        return sny_.data();
    }
    const float *
    Nz() const
    {
        return snz_.data();
    }
    const uint32_t *
    Pix() const
    {
        return pix_.data();
    }
    DepRec *
    Acc()
    {
        return acc_.data();
    }
    const DepRec *
    Acc() const
    {
        return acc_.data();
    }
    float
    MaxR2() const
    {
        return maxR2_;
    }
    uint32_t
    Blocks() const
    {
        return (count_ + uint32_t(SimdLanes) - 1u) / uint32_t(SimdLanes);
    }

    // getR2(pix) -> radius^2 of that pixel's hitpoint this pass.
    template <class GetR2>
    void
    Build(const BuildArgs &a, uint32_t *slotOfPix, GetR2 &&getR2)
    {
        using namespace hitset_detail;
        count_ = uint32_t(a.count);
        words_ = a.pool ? a.pool->Words() : 0;
        maxR2_ = 0.f;
        if (count_ == 0)
            return;
        const RecordPool &pool = *a.pool;
        const uint32_t words = words_;
        const uint32_t nSegs = pool.SegCount();
        const uint32_t *fatSrc = pool.Base();
        const uint32_t *pixSrc = pool.SideBase();

        // Morton frame.
        float ext = 0.f;
        for (int k = 0; k < 3; ++k)
            ext = std::max(ext, a.box.hi[k] - a.box.lo[k]);
        const float scale = ext > 0.f ? 1023.f / ext : 0.f;
        const float lo0 = a.box.lo[0], lo1 = a.box.lo[1], lo2 = a.box.lo[2];

        segOff_.Reserve(std::size_t(nSegs) + 1u);
        {
            uint32_t run = 0;
            for (uint32_t s = 0; s < nSegs; ++s)
                {
                    segOff_[s] = run;
                    run += pool.SegFill(s);
                }
            segOff_[nSegs] = run;
        }
        pairsA_.Reserve(count_);
        pairsB_.Reserve(count_);
        uint64_t *pairsA = pairsA_.data();

        // 1. Morton keys.
        ParallelDynamic(
            nSegs, 2,
            [&](uint32_t, uint64_t s0, uint64_t s1)
                {
                    for (uint64_t s = s0; s != s1; ++s)
                        {
                            const uint32_t fill = pool.SegFill(uint32_t(s));
                            const uint32_t id0 = uint32_t(s) << kSegLog2;
                            uint64_t *out = pairsA + segOff_[s];
                            for (uint32_t i = 0; i < fill; ++i)
                                {
                                    const uint32_t *r
                                        = fatSrc + std::size_t(id0 + i) * words;
                                    auto q = [&](uint32_t w, float lo)
                                        {
                                            const float t
                                                = (AsFloat(w) - lo) * scale;
                                            return uint32_t(
                                                std::clamp(t, 0.f, 1023.f));
                                        };
                                    const uint32_t key
                                        = Spread10(q(r[0], lo0))
                                          | (Spread10(q(r[1], lo1)) << 1)
                                          | (Spread10(q(r[2], lo2)) << 2);
                                    out[i] = (uint64_t(key) << 32) | (id0 + i);
                                }
                        }
                });

        // 2. Sort.
        const uint64_t *sorted
            = RadixSortByKey(pairsA, pairsB_.data(), count_, 30);

        // 3. Permute into slot order.
        const uint32_t pad = uint32_t(SimdLanes);
        fat_.Reserve(std::size_t(count_) * words);
        sx_.Reserve(count_ + pad);
        sy_.Reserve(count_ + pad);
        sz_.Reserve(count_ + pad);
        sr2_.Reserve(count_ + pad);
        pix_.Reserve(count_ + pad);
        acc_.Reserve(count_ + pad);
        const bool normals = a.wantNormals && a.ngWord >= 0;
        if (normals)
            {
                snx_.Reserve(count_ + pad);
                sny_.Reserve(count_ + pad);
                snz_.Reserve(count_ + pad);
            }
        std::unique_ptr<Padded<float>[]> wmax(new Padded<float>[WorkerCount()]);
        for (uint32_t w = 0; w < WorkerCount(); ++w)
            wmax[w].v = 0.f;

        uint32_t *fat = fat_.data();
        const int ngw = a.ngWord;
        ParallelChunks(
            count_, 1u << 12,
            [&](uint32_t w, uint64_t b, uint64_t e)
                {
                    constexpr uint64_t kAhead = 8;
                    float mx = wmax[w].v;
                    for (uint64_t s = b; s != e; ++s)
                        {
                            if (s + kAhead < e)
                                {
                                    const uint32_t pid
                                        = uint32_t(sorted[s + kAhead]);
                                    const char *pr
                                        = reinterpret_cast<const char *>(
                                            fatSrc + std::size_t(pid) * words);
                                    for (uint32_t o = 0; o < words * 4u;
                                         o += 64u)
                                        _mm_prefetch(pr + o, _MM_HINT_T0);
                                    _mm_prefetch(reinterpret_cast<const char *>(
                                                     pixSrc + pid),
                                                 _MM_HINT_T0);
                                }
                            const uint32_t id = uint32_t(sorted[s]);
                            const uint32_t *r
                                = fatSrc + std::size_t(id) * words;
                            std::memcpy(fat + std::size_t(s) * words, r,
                                        words * sizeof(uint32_t));
                            const uint32_t px = pixSrc[id];
                            pix_[s] = px;
                            sx_[s] = AsFloat(r[0]);
                            sy_[s] = AsFloat(r[1]);
                            sz_[s] = AsFloat(r[2]);
                            // Same rounding as the sphere test the radius
                            // was always used R = sqrt(R2), test R*R.
                            const float R = std::sqrt(getR2(px));
                            const float r2 = R * R;
                            sr2_[s] = r2;
                            mx = std::max(mx, r2);
                            if (normals)
                                {
                                    snx_[s] = AsFloat(r[ngw + 0]);
                                    sny_[s] = AsFloat(r[ngw + 1]);
                                    snz_[s] = AsFloat(r[ngw + 2]);
                                }
                            slotOfPix[px] = uint32_t(s);
                        }
                    wmax[w].v = mx;
                });
        for (uint32_t w = 0; w < WorkerCount(); ++w)
            maxR2_ = std::max(maxR2_, wmax[w].v);

        // Tail lanes of the last block never match anything.
        for (uint32_t i = 0; i < pad; ++i)
            {
                const uint32_t s = count_ + i;
                sx_[s] = sy_[s] = sz_[s] = 0.f;
                sr2_[s] = -1.f;
                pix_[s] = INVALID_HP;
                if (normals)
                    snx_[s] = sny_[s] = snz_[s] = 0.f;
                acc_[s] = DepRec{ 0.f, 0.f, 0.f, 0u };
            }
    }

  private:
    uint32_t count_ = 0;
    uint32_t words_ = 0;
    float maxR2_ = 0.f;
    ParBuffer<uint64_t> pairsA_, pairsB_;
    ParBuffer<uint32_t> segOff_;
    ParBuffer<uint32_t> fat_, pix_;
    ParBuffer<float> sx_, sy_, sz_, sr2_, snx_, sny_, snz_;
    ParBuffer<DepRec> acc_;
};

} // namespace sppm
} // namespace lux2

#endif // LUX2_INTEGRATORS_SPPM_HITSET_H
