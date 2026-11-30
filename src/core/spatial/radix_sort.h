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

// Chunked LSD radix sort for the hash grid and the SPPM log.

#ifndef LUX2_CORE_SPATIAL_RADIX_SORT_H
#define LUX2_CORE_SPATIAL_RADIX_SORT_H

#include <tbb/parallel_for.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <vector>

namespace lux2
{
    // Chunk sizes shared across the hashgrid and SPPM.
    //
    // kGrainData: data parallel loops with a cheap O(1) combine. Fine grain is
    //  free. Smaller -> scheduling dominates; larger -> tail imbalance.
    //
    // kGrainScan: elementwise reduce over independent elements with
    //  an O(1) per-task combine. 1<<14 balances launch cost and cache.
    //
    // kGrainSort: radix sort and the point build. Cost grows linearly with
    //  the chunk count. Finer grain costs more than it saves.
    inline constexpr uint32_t kGrainData = 1u << 10;
    inline constexpr uint32_t kGrainScan = 1u << 14;
    inline constexpr uint32_t kGrainSort = 1u << 16;

    // LSD radix sort of `n` (key<<32 | index) pairs keyed by the high
    // 32 bits using 12-bit digits.
    inline uint64_t *RadixSortByKey(uint64_t *a, uint64_t *b, uint32_t n,
                                    uint32_t slotBits)
    {
        if (n <= 1u)
            return a;
        const uint32_t numChunks =
            (n + kGrainSort - 1u) / kGrainSort;
        const uint32_t w = 12u;
        const uint32_t numPasses = (slotBits + w - 1u) / w;

        std::vector<uint32_t> hist(std::size_t(numChunks) * (1u << w), 0u);

        uint64_t *src = a;
        uint64_t *dst = b;
        for (uint32_t pass = 0; pass < numPasses; ++pass)
        {
            const uint32_t shift = 32u + pass * w;
            const uint32_t pw =
                std::min(w, slotBits - pass * w); // last pass may be narrow
            const uint64_t pmask = (1ull << pw) - 1ull;

            tbb::parallel_for(
                tbb::blocked_range<uint32_t>(0u, numChunks),
                [&](const tbb::blocked_range<uint32_t> &chunks)
                {
                    for (uint32_t c = chunks.begin(); c != chunks.end(); ++c)
                    {
                        uint32_t *row = &hist[std::size_t(c) << w];
                        const uint32_t r0 = c * kGrainSort;
                        const uint32_t r1 = std::min(r0 + kGrainSort, n);
                        for (uint32_t i = r0; i < r1; ++i)
                            row[(src[i] >> shift) & pmask]++;
                    }
                });

            // Exclusive scan over (digit, chunk) so the sort stays stable.
            uint32_t run = 0;
            const uint32_t digits = 1u << pw;
            for (uint32_t d = 0; d < digits; ++d)
                for (uint32_t c = 0; c < numChunks; ++c)
                {
                    uint32_t *cell = &hist[std::size_t(c) << w] + d;
                    const uint32_t cnt = *cell;
                    *cell = run;
                    run += cnt;
                }
            assert(run == n);

            tbb::parallel_for(
                tbb::blocked_range<uint32_t>(0u, numChunks),
                [&](const tbb::blocked_range<uint32_t> &chunks)
                {
                    for (uint32_t c = chunks.begin(); c != chunks.end(); ++c)
                    {
                        uint32_t *row = &hist[std::size_t(c) << w];
                        const uint32_t r0 = c * kGrainSort;
                        const uint32_t r1 = std::min(r0 + kGrainSort, n);
                        for (uint32_t i = r0; i < r1; ++i)
                            dst[row[(src[i] >> shift) & pmask]++] = src[i];
                    }
                });

            if (pass + 1u < numPasses)
                std::fill(hist.begin(), hist.end(), 0u);

            std::swap(src, dst);
        }
        return src;
    }

} // namespace lux2

#endif // LUX2_CORE_SPATIAL_RADIX_SORT_H
