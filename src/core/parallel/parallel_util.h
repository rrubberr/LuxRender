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

// Persistent worker primitives.
//   RunWorkers(fn)               fn(w) once per worker slot, w in [0, W).
//   ParallelDynamic(n, g, fn)    fn(w, begin, end) over [0, n) in claims of g.
//   ParallelChunks(n, ming, fn)  as above with g chosen from n and W.
// W is the arena concurrency, so worker state indexed by w is a dense
// array of WorkerCount() entries.

#ifndef LUX2_CORE_PARALLEL_PARALLEL_UTIL_H
#define LUX2_CORE_PARALLEL_PARALLEL_UTIL_H

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/partitioner.h>
#include <tbb/task_arena.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace lux2
{
    inline constexpr std::size_t kCacheLine = 64;

    // Number of worker slots in the current arena.
    inline uint32_t WorkerCount()
    {
        return uint32_t(std::max(1, tbb::this_task_arena::max_concurrency()));
    }

    // One aligned slot per worker.
    template <class T>
    struct alignas(128) Padded
    {
        T v{};
    };

    // Shared claim counter on its own cache line.
    struct alignas(128) ClaimCounter
    {
        std::atomic<uint64_t> next{0};
        uint64_t Claim(uint64_t grain)
        {
            return next.fetch_add(grain, std::memory_order_relaxed);
        }
    };

    // Run fn(w) once for each worker slot. Each call is expected to drain
    // counters, so it does not matter which thread runs which slot or
    // whether slots run concurrently or back to back.
    template <class F>
    inline void RunWorkers(F &&fn)
    {
        const uint32_t n = WorkerCount();
        if (n == 1)
        {
            fn(0u);
            return;
        }
        tbb::parallel_for(
            tbb::blocked_range<uint32_t>(0u, n, 1u),
            [&](const tbb::blocked_range<uint32_t> &r)
            {
                for (uint32_t w = r.begin(); w != r.end(); ++w)
                    fn(w);
            },
            tbb::simple_partitioner());
    }

    // fn(w, begin, end) over [0, n), claimed `grain` at a time.
    template <class F>
    inline void ParallelDynamic(uint64_t n, uint64_t grain, F &&fn)
    {
        if (n == 0)
            return;
        grain = std::max<uint64_t>(grain, 1);
        const uint64_t claims = (n + grain - 1) / grain;
        if (claims == 1 || WorkerCount() == 1)
        {
            fn(0u, uint64_t(0), n);
            return;
        }
        ClaimCounter cc;
        const uint32_t nw = uint32_t(std::min<uint64_t>(WorkerCount(), claims));
        tbb::parallel_for(
            tbb::blocked_range<uint32_t>(0u, nw, 1u),
            [&](const tbb::blocked_range<uint32_t> &r)
            {
                for (uint32_t w = r.begin(); w != r.end(); ++w)
                    for (;;)
                    {
                        const uint64_t b = cc.Claim(grain);
                        if (b >= n)
                            break;
                        fn(w, b, std::min(n, b + grain));
                    }
            },
            tbb::simple_partitioner());
    }

    // Grain for a uniform loop gives ~16 claims per worker, never below `minGrain`.
    inline uint64_t AutoGrain(uint64_t n, uint64_t minGrain)
    {
        const uint64_t target = n / (uint64_t(WorkerCount()) * 16u);
        return std::max<uint64_t>(minGrain, target);
    }

    template <class F>
    inline void ParallelChunks(uint64_t n, uint64_t minGrain, F &&fn)
    {
        ParallelDynamic(n, AutoGrain(n, minGrain), std::forward<F>(fn));
    }

} // namespace lux2

#endif // LUX2_CORE_PARALLEL_PARALLEL_UTIL_H
