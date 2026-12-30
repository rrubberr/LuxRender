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

// Hashed point grid over a RecordPool. Steps:
//   1. key pass       pair = (slot << 32 | record id), transposed loads.
//   2. radix sort     RadixSortByKey (parallel scan).
//   3. cell starts    every range writes the cellStart entries it owns.
//   4. payload        sorted order copy of the records (sequential writes).

#ifndef LUX2_CORE_SPATIAL_POINT_GRID_H
#define LUX2_CORE_SPATIAL_POINT_GRID_H

#include "core/math/math.h"
#include "core/math/simd_transpose.h"
#include "core/math/vecp.h"
#include "core/memory/par_buffer.h"
#include "core/memory/record_pool.h"
#include "core/parallel/parallel_util.h"
#include "core/spatial/radix_sort.h"

#include <enoki/array.h>

#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>

#include <immintrin.h>

namespace lux2
{
namespace pointgrid_detail
{
inline uint32_t
NextPow2(uint32_t v)
{
    constexpr uint32_t kFloor = 1024u;
    constexpr uint32_t kMax = 1u << 30;
    if (v <= kFloor)
        return kFloor;
    if (v > kMax)
        return kMax;
    return 1u << (32u - static_cast<uint32_t>(__builtin_clz(v - 1u)));
}

// Teschner et al. cell hash multipliers; pow2 slot count.
constexpr uint32_t HASH_X = 73856093u;
constexpr uint32_t HASH_Y = 19349663u;
constexpr uint32_t HASH_Z = 83492791u;

inline uint32_t
SlotHash(int ix, int iy, int iz)
{
    return (uint32_t(ix) * HASH_X) ^ (uint32_t(iy) * HASH_Y)
           ^ (uint32_t(iz) * HASH_Z);
}
inline UInt32P
SlotHashP(const Int32P &ix, const Int32P &iy, const Int32P &iz)
{
    const UInt32P ux = enoki::reinterpret_array<UInt32P>(ix);
    const UInt32P uy = enoki::reinterpret_array<UInt32P>(iy);
    const UInt32P uz = enoki::reinterpret_array<UInt32P>(iz);
    return (ux * HASH_X) ^ (uy * HASH_Y) ^ (uz * HASH_Z);
}
} // namespace pointgrid_detail

class PointGrid
{
  public:
    static constexpr uint32_t kWords = 8;

    struct BuildInput
    {
        const RecordPool *pool = nullptr; // 8 word records, x y z first
        uint64_t count = 0;               // valid records in the pool
        float lo[3] = { 0, 0, 0 };        // bbox of the record positions
        float hi[3] = { 0, 0, 0 };
        float cellRadius = 0.f; // cell edge = 2 * cellRadius
        float pad = 0.f;        // bbox expansion (>= cellRadius)
    };

    PointGrid() = default;
    PointGrid(const PointGrid &) = delete;
    PointGrid &operator=(const PointGrid &) = delete;

    bool
    Empty() const
    {
        return count_ == 0;
    }
    // Forget the contents.
    void
    Clear()
    {
        count_ = 0;
        slots_ = slotMask_ = 0;
    }
    uint32_t
    Count() const
    {
        return count_;
    }
    uint32_t
    SlotMask() const
    {
        return slotMask_;
    }
    float
    InvCell() const
    {
        return invCell_;
    }
    const float *
    Min() const
    {
        return min_;
    }
    const float *
    Max() const
    {
        return max_;
    }
    const uint32_t *
    Payload() const
    {
        return payload_.data();
    }
    const uint32_t *
    CellStart() const
    {
        return cellStart_.data();
    }

    // Cell coordinate of one position along axis k.
    int
    CellOf(float v, int k) const
    {
        return int(std::floor((v - min_[k]) * invCell_));
    }
    uint32_t
    SlotOfCell(int ix, int iy, int iz) const
    {
        return pointgrid_detail::SlotHash(ix, iy, iz) & slotMask_;
    }

    void
    Build(const BuildInput &in)
    {
        using namespace pointgrid_detail;
        count_ = uint32_t(in.count);
        if (count_ == 0)
            {
                slots_ = slotMask_ = 0;
                return;
            }
        assert(in.pool && in.pool->Words() == kWords);
        assert(in.cellRadius > 0.f);

        for (int k = 0; k < 3; ++k)
            {
                min_[k] = in.lo[k] - in.pad;
                max_[k] = in.hi[k] + in.pad;
            }
        invCell_ = 1.f / (2.f * in.cellRadius);
        slots_ = NextPow2(count_ + count_ / 2u);
        slotMask_ = slots_ - 1u;

        const RecordPool &pool = *in.pool;
        const uint32_t nSegs = pool.SegCount();

        // Pair offset of each segment (serial, one add per segment, the
        // whole scan is ~count/4096 entries).
        segOff_.Reserve(std::size_t(nSegs) + 1u);
        {
            uint32_t run = 0;
            for (uint32_t s = 0; s < nSegs; ++s)
                {
                    segOff_[s] = run;
                    run += pool.SegFill(s);
                }
            segOff_[nSegs] = run;
            assert(run == count_);
        }

        pairsA_.Reserve(count_);
        pairsB_.Reserve(count_);
        uint64_t *pairsA = pairsA_.data();

        // 1. Keys. Records inside a segment are consecutive, so the
        //    transposed load below reads memory strictly sequentially.
        {
            const uint32_t *base = pool.Base();
            const FloatP minX(min_[0]), minY(min_[1]), minZ(min_[2]);
            const float inv = invCell_;
            const uint32_t mask = slotMask_;
            ParallelDynamic(
                nSegs, 2,
                [&](uint32_t, uint64_t s0, uint64_t s1)
                    {
                        for (uint64_t s = s0; s != s1; ++s)
                            {
                                const uint32_t fill = pool.SegFill(uint32_t(s));
                                const uint32_t id0 = uint32_t(s) << kSegLog2;
                                uint64_t *out = pairsA + segOff_[s];
                                for (uint32_t i = 0; i < fill;
                                     i += uint32_t(SimdLanes))
                                    {
                                        alignas(64) uint32_t recA[SimdLanes];
                                        for (uint32_t l = 0; l < SimdLanes; ++l)
                                            recA[l]
                                                = id0
                                                  + std::min(i + l, fill - 1u);
                                        const UInt32P lane
                                            = enoki::arange<UInt32P>();
                                        const MaskP ok = (UInt32P(i) + lane)
                                                         < UInt32P(fill);
                                        alignas(64) SimdVec f[kWords];
                                        LoadRecords<int(kWords)>(f, base, recA,
                                                                 LaneBits(ok));
                                        const FloatP x(f[0]), y(f[1]), z(f[2]);
                                        const Int32P cx
                                            = enoki::floor2int<Int32P>(
                                                (x - minX) * FloatP(inv));
                                        const Int32P cy
                                            = enoki::floor2int<Int32P>(
                                                (y - minY) * FloatP(inv));
                                        const Int32P cz
                                            = enoki::floor2int<Int32P>(
                                                (z - minZ) * FloatP(inv));
                                        const UInt32P h = SlotHashP(cx, cy, cz)
                                                          & UInt32P(mask);
                                        alignas(64) uint32_t hA[SimdLanes];
                                        enoki::store_unaligned(hA, h);
                                        const uint32_t n = std::min<uint32_t>(
                                            uint32_t(SimdLanes), fill - i);
                                        for (uint32_t l = 0; l < n; ++l)
                                            out[i + l]
                                                = (uint64_t(hA[l]) << 32)
                                                  | uint64_t(id0 + i + l);
                                    }
                            }
                    });
        }

        // 2. Sort by slot.
        const uint64_t *sorted
            = RadixSortByKey(pairsA, pairsB_.data(), count_, SlotBits());

        // 3. Cell starts. Each range owns the slots between the previous
        //    pair's slot and its own last pair's slot.
        cellStart_.Reserve(std::size_t(slots_) + 1u);
        uint32_t *cs = cellStart_.data();
        const uint32_t total = count_;
        ParallelChunks(
            total, 1u << 15,
            [&](uint32_t, uint64_t b, uint64_t e)
                {
                    uint32_t q = b ? uint32_t(sorted[b - 1] >> 32) + 1u : 0u;
                    for (uint64_t i = b; i != e; ++i)
                        {
                            const uint32_t s = uint32_t(sorted[i] >> 32);
                            for (; q <= s; ++q)
                                cs[q] = uint32_t(i);
                            // Skip ahead over duplicates.
                        }
                });
        {
            const uint32_t first = uint32_t(sorted[total - 1] >> 32) + 1u;
            const uint64_t tail = uint64_t(slots_) + 1u - first;
            ParallelChunks(tail, 1u << 16,
                           [&](uint32_t, uint64_t b, uint64_t e)
                               {
                                   for (uint64_t q = b; q != e; ++q)
                                       cs[first + q] = total;
                               });
        }

        // 4. Payload in sorted order. Sequential writes; random reads
        //    are prefetched a few records ahead.
        payload_.Reserve(std::size_t(total) * kWords);
        uint32_t *payload = payload_.data();
        const uint32_t *base = pool.Base();
        ParallelChunks(
            total, 1u << 13,
            [&](uint32_t, uint64_t b, uint64_t e)
                {
                    constexpr uint64_t kAhead = 12;
                    for (uint64_t pos = b; pos != e; ++pos)
                        {
                            if (pos + kAhead < e)
                                _mm_prefetch(reinterpret_cast<const char *>(
                                                 base
                                                 + std::size_t(uint32_t(
                                                       sorted[pos + kAhead]))
                                                       * kWords),
                                             _MM_HINT_T0);
                            const uint32_t id = uint32_t(sorted[pos]);
                            std::memcpy(payload + std::size_t(pos) * kWords,
                                        base + std::size_t(id) * kWords,
                                        kWords * sizeof(uint32_t));
                        }
                });
    }

  private:
    uint32_t
    SlotBits() const
    {
        uint32_t b = 1u;
        while ((1u << b) < slots_)
            ++b;
        return b;
    }

    uint32_t count_ = 0;
    uint32_t slots_ = 0;
    uint32_t slotMask_ = 0;
    float invCell_ = 0.f;
    float min_[3] = { 0, 0, 0 };
    float max_[3] = { 0, 0, 0 };

    ParBuffer<uint64_t> pairsA_, pairsB_;
    ParBuffer<uint32_t> segOff_;
    ParBuffer<uint32_t> payload_;   // count * kWords, sorted by slot
    ParBuffer<uint32_t> cellStart_; // slots + 1
};

} // namespace lux2

#endif // LUX2_CORE_SPATIAL_POINT_GRID_H
