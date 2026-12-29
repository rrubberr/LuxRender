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
        return m_count == 0;
    }
    // Forget the contents.
    void
    Clear()
    {
        m_count = 0;
        m_slots = m_slotMask = 0;
    }
    uint32_t
    Count() const
    {
        return m_count;
    }
    uint32_t
    SlotMask() const
    {
        return m_slotMask;
    }
    float
    InvCell() const
    {
        return m_invCell;
    }
    const float *
    Min() const
    {
        return m_min;
    }
    const float *
    Max() const
    {
        return m_max;
    }
    const uint32_t *
    Payload() const
    {
        return m_payload.data();
    }
    const uint32_t *
    CellStart() const
    {
        return m_cellStart.data();
    }

    // Cell coordinate of one position along axis k.
    int
    CellOf(float v, int k) const
    {
        return int(std::floor((v - m_min[k]) * m_invCell));
    }
    uint32_t
    SlotOfCell(int ix, int iy, int iz) const
    {
        return pointgrid_detail::SlotHash(ix, iy, iz) & m_slotMask;
    }

    void
    Build(const BuildInput &in)
    {
        using namespace pointgrid_detail;
        m_count = uint32_t(in.count);
        if (m_count == 0)
            {
                m_slots = m_slotMask = 0;
                return;
            }
        assert(in.pool && in.pool->Words() == kWords);
        assert(in.cellRadius > 0.f);

        for (int k = 0; k < 3; ++k)
            {
                m_min[k] = in.lo[k] - in.pad;
                m_max[k] = in.hi[k] + in.pad;
            }
        m_invCell = 1.f / (2.f * in.cellRadius);
        m_slots = NextPow2(m_count + m_count / 2u);
        m_slotMask = m_slots - 1u;

        const RecordPool &pool = *in.pool;
        const uint32_t nSegs = pool.SegCount();

        // Pair offset of each segment (serial, one add per segment, the
        // whole scan is ~count/4096 entries).
        m_segOff.Reserve(std::size_t(nSegs) + 1u);
        {
            uint32_t run = 0;
            for (uint32_t s = 0; s < nSegs; ++s)
                {
                    m_segOff[s] = run;
                    run += pool.SegFill(s);
                }
            m_segOff[nSegs] = run;
            assert(run == m_count);
        }

        m_pairsA.Reserve(m_count);
        m_pairsB.Reserve(m_count);
        uint64_t *pairsA = m_pairsA.data();

        // 1. Keys. Records inside a segment are consecutive, so the
        //    transposed load below reads memory strictly sequentially.
        {
            const uint32_t *base = pool.Base();
            const FloatP minX(m_min[0]), minY(m_min[1]), minZ(m_min[2]);
            const float inv = m_invCell;
            const uint32_t mask = m_slotMask;
            ParallelDynamic(
                nSegs, 2,
                [&](uint32_t, uint64_t s0, uint64_t s1)
                    {
                        for (uint64_t s = s0; s != s1; ++s)
                            {
                                const uint32_t fill = pool.SegFill(uint32_t(s));
                                const uint32_t id0 = uint32_t(s) << kSegLog2;
                                uint64_t *out = pairsA + m_segOff[s];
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
            = RadixSortByKey(pairsA, m_pairsB.data(), m_count, SlotBits());

        // 3. Cell starts. Each range owns the slots between the previous
        //    pair's slot and its own last pair's slot.
        m_cellStart.Reserve(std::size_t(m_slots) + 1u);
        uint32_t *cs = m_cellStart.data();
        const uint32_t total = m_count;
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
            const uint64_t tail = uint64_t(m_slots) + 1u - first;
            ParallelChunks(tail, 1u << 16,
                           [&](uint32_t, uint64_t b, uint64_t e)
                               {
                                   for (uint64_t q = b; q != e; ++q)
                                       cs[first + q] = total;
                               });
        }

        // 4. Payload in sorted order. Sequential writes; random reads
        //    are prefetched a few records ahead.
        m_payload.Reserve(std::size_t(total) * kWords);
        uint32_t *payload = m_payload.data();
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
        while ((1u << b) < m_slots)
            ++b;
        return b;
    }

    uint32_t m_count = 0;
    uint32_t m_slots = 0;
    uint32_t m_slotMask = 0;
    float m_invCell = 0.f;
    float m_min[3] = { 0, 0, 0 };
    float m_max[3] = { 0, 0, 0 };

    ParBuffer<uint64_t> m_pairsA, m_pairsB;
    ParBuffer<uint32_t> m_segOff;
    ParBuffer<uint32_t> m_payload;   // count * kWords, sorted by slot
    ParBuffer<uint32_t> m_cellStart; // slots + 1
};

} // namespace lux2

#endif // LUX2_CORE_SPATIAL_POINT_GRID_H
