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

// Chunked LSD radix sort.

#ifndef LUX2_CORE_SPATIAL_RADIX_SORT_H
#define LUX2_CORE_SPATIAL_RADIX_SORT_H

#include "core/parallel/parallel_util.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>

namespace lux2
{
// Chunk sizes shared across the hashgrid and SPPM.
//    kGrainData: data parallel loops with a cheap O(1) combine.
//    kGrainScan: elementwise loops over independent elements.
//    kGrainSort: upper bound on a radix chunk (smaller = smaller chunk).
inline constexpr uint32_t kGrainData = 1u << 10;
inline constexpr uint32_t kGrainScan = 1u << 14;
inline constexpr uint32_t kGrainSort = 1u << 16;

namespace radix_detail
{
// Smallest chunk worth a 2^w-entry histogram.
inline constexpr uint32_t kMinChunk = 1u << 13;
inline constexpr uint32_t kSerialBelow = 1u << 12;
inline constexpr uint32_t kMaxDigitBits = 12;
} // namespace radix_detail

// Sort `n` (key<<32 | payload) pairs by the high word key bits
// [0, keyBits). `a` holds the input, `b` is scratch of the same size.
// Returns whichever of a/b holds the sorted result.
inline uint64_t *
RadixSortByKey(uint64_t *a, uint64_t *b, uint32_t n, uint32_t keyBits)
{
    using namespace radix_detail;
    if (n <= 1u || keyBits == 0u)
        return a;

    const uint32_t numPasses = (keyBits + kMaxDigitBits - 1u) / kMaxDigitBits;
    const uint32_t w = (keyBits + numPasses - 1u) / numPasses;
    const uint32_t digits = 1u << w;

    if (n < kSerialBelow)
        {
            // Not worth a parallel region; same stable ordering.
            std::stable_sort(a, a + n,
                             [&](uint64_t x, uint64_t y)
                                 {
                                     const uint64_t m
                                         = (keyBits >= 32u)
                                               ? ~0ull
                                               : ((1ull << keyBits) - 1ull);
                                     return ((x >> 32) & m) < ((y >> 32) & m);
                                 });
            return a;
        }

    // Enough chunks to keep every worker busy (4 per worker),
    // none larger than kGrainSort and none smaller than kMinChunk.
    const uint32_t wantChunks = WorkerCount() * 4u;
    uint32_t chunk = (n + wantChunks - 1u) / wantChunks;
    chunk = std::clamp(chunk, kMinChunk, kGrainSort);
    const uint32_t numChunks = (n + chunk - 1u) / chunk;

    // Each chunk zeroes its own row below.
    std::unique_ptr<uint32_t[]> hist(
        new uint32_t[std::size_t(numChunks) * digits]);
    std::unique_ptr<uint32_t[]> digitBase(new uint32_t[digits + 1u]);

    uint64_t *src = a;
    uint64_t *dst = b;
    for (uint32_t pass = 0; pass < numPasses; ++pass)
        {
            const uint32_t shift = 32u + pass * w;
            const uint32_t pw = std::min(w, keyBits - pass * w);
            const uint64_t pmask = (1ull << pw) - 1ull;
            const uint32_t pd = 1u << pw;

            // 1. Per-chunk histograms.
            ParallelDynamic(
                numChunks, 1,
                [&](uint32_t, uint64_t c0, uint64_t c1)
                    {
                        for (uint64_t c = c0; c != c1; ++c)
                            {
                                uint32_t *row = &hist[std::size_t(c) * digits];
                                std::memset(row, 0, pd * sizeof(uint32_t));
                                const uint32_t r0 = uint32_t(c) * chunk;
                                const uint32_t r1 = std::min(r0 + chunk, n);
                                for (uint32_t i = r0; i < r1; ++i)
                                    row[(src[i] >> shift) & pmask]++;
                            }
                    });

            // 2. Column totals, parallel over digit ranges. Each task reads
            //    a contiguous slice of every chunk's row.
            constexpr uint32_t kDigitSlice = 64;
            const uint32_t slices = (pd + kDigitSlice - 1u) / kDigitSlice;
            ParallelDynamic(
                slices, 1,
                [&](uint32_t, uint64_t s0, uint64_t s1)
                    {
                        for (uint64_t s = s0; s != s1; ++s)
                            {
                                const uint32_t d0 = uint32_t(s) * kDigitSlice;
                                const uint32_t d1
                                    = std::min(d0 + kDigitSlice, pd);
                                for (uint32_t d = d0; d < d1; ++d)
                                    digitBase[d] = 0;
                                for (uint32_t c = 0; c < numChunks; ++c)
                                    {
                                        const uint32_t *row
                                            = &hist[std::size_t(c) * digits];
                                        for (uint32_t d = d0; d < d1; ++d)
                                            digitBase[d] += row[d];
                                    }
                            }
                    });

            // 3. Exclusive scan over the digit totals (<= 4096 entries).
            uint32_t run = 0;
            for (uint32_t d = 0; d < pd; ++d)
                {
                    const uint32_t t = digitBase[d];
                    digitBase[d] = run;
                    run += t;
                }
            assert(run == n);

            // 4. Per-(chunk, digit) starting offsets, parallel over digit
            // ranges.
            ParallelDynamic(
                slices, 1,
                [&](uint32_t, uint64_t s0, uint64_t s1)
                    {
                        for (uint64_t s = s0; s != s1; ++s)
                            {
                                const uint32_t d0 = uint32_t(s) * kDigitSlice;
                                const uint32_t d1
                                    = std::min(d0 + kDigitSlice, pd);
                                uint32_t acc[kDigitSlice];
                                for (uint32_t d = d0; d < d1; ++d)
                                    acc[d - d0] = digitBase[d];
                                for (uint32_t c = 0; c < numChunks; ++c)
                                    {
                                        uint32_t *row
                                            = &hist[std::size_t(c) * digits];
                                        for (uint32_t d = d0; d < d1; ++d)
                                            {
                                                const uint32_t cnt = row[d];
                                                row[d] = acc[d - d0];
                                                acc[d - d0] += cnt;
                                            }
                                    }
                            }
                    });

            // 5. Scatter.
            ParallelDynamic(
                numChunks, 1,
                [&](uint32_t, uint64_t c0, uint64_t c1)
                    {
                        for (uint64_t c = c0; c != c1; ++c)
                            {
                                uint32_t *row = &hist[std::size_t(c) * digits];
                                const uint32_t r0 = uint32_t(c) * chunk;
                                const uint32_t r1 = std::min(r0 + chunk, n);
                                for (uint32_t i = r0; i < r1; ++i)
                                    {
                                        const uint64_t v = src[i];
                                        dst[row[(v >> shift) & pmask]++] = v;
                                    }
                            }
                    });

            std::swap(src, dst);
        }
    return src;
}

} // namespace lux2

#endif // LUX2_CORE_SPATIAL_RADIX_SORT_H
