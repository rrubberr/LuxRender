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

#ifndef LUX2_CORE_SPATIAL_HASH_GRID_DEBUG_H
#define LUX2_CORE_SPATIAL_HASH_GRID_DEBUG_H

#include <cstdint>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
#include <x86intrin.h>
#define LUX2_SPPM_RDTSC 1
#endif

namespace lux2
{
    // Substeps of HashGrid::BuildSpheres.
    enum SppmGridStep
    {
        SPPM_GRID_REDUCE = 0, // bbox / maxR parallel_reduce
        SPPM_GRID_PAYLOAD,    // m_payload.assign (serial copy)
        SPPM_GRID_EMIT,       // splat emit + compaction memcpy
        SPPM_GRID_SORT,       // RadixSortBySlot
        SPPM_GRID_CELLSTART,  // cellStart fill (lower_bound per slot)
        SPPM_GRID_BUCKET,     // bucket fill
        SPPM_GRID_COUNT
    };

    // Photon time breakdown.
    struct PhotonStats
    {
        uint64_t chunk = 0;      // whole photon-range lambda
        uint64_t trace = 0;      // Advance<Dir::Light>
        uint64_t deposit = 0;    // Deposit() call
        uint64_t visit = 0;      // visitor lambda body
        uint64_t atomics = 0;    // per-lane fetch_add loop
        uint64_t walkIters = 0;  // WalkBucket loop iterations
        uint64_t candidates = 0; // popcount of lane bits per walk step
        uint64_t visits = 0;     // visitor invocations (after none(ok))
        uint64_t hitLanes = 0;   // popcount(ok) per visitor invocation
        // Pairs that survive the BSDF/phase eval (f > 0) and actually
        // deposit.
        uint64_t accepted = 0;
    };

    inline unsigned long long SppmRdtsc()
    {
#ifdef LUX2_SPPM_RDTSC
        return __rdtsc();
#else
        return 0ull;
#endif
    }
} // namespace lux2

#ifdef LUX2_SPPM_DEBUG

namespace lux2
{
    // This thread's photon accumulator.
    inline PhotonStats &SppmPhotonStats()
    {
        static thread_local PhotonStats s;
        return s;
    }

    // Cycle counter recording into one PhotonStats field.
    class SppmPhotonTimer
    {
    public:
        explicit SppmPhotonTimer(uint64_t PhotonStats::*field)
            : m_field(field), m_t0(SppmRdtsc())
        {
        }
        ~SppmPhotonTimer()
        {
            SppmPhotonStats().*m_field += uint64_t(SppmRdtsc() - m_t0);
        }
        SppmPhotonTimer(const SppmPhotonTimer &) = delete;
        SppmPhotonTimer &operator=(const SppmPhotonTimer &) = delete;

    private:
        uint64_t PhotonStats::*m_field;
        unsigned long long m_t0;
    };

    // Sum this thread's PhotonStats into totals.
    void SppmPhotonFlush();

    // Wall cycles (__rdtsc) spanned by the PhotonPhase plus worker
    // thread count.
    void SppmPhotonPhaseWall(unsigned long long cycles, uint32_t threads);

    // Lane counters recorded from WalkBucket.
    inline void SppmPhotonWalkStep(uint32_t nLanes)
    {
        PhotonStats &s = SppmPhotonStats();
        ++s.walkIters;
        s.candidates += nLanes;
    }
    inline void SppmPhotonVisit(uint32_t nHit)
    {
        PhotonStats &s = SppmPhotonStats();
        ++s.visits;
        s.hitLanes += nHit;
    }
    // Pairs accepted by the eval (f > 0), summed over lanes.
    inline void SppmPhotonAccept(uint32_t nAccepted)
    {
        SppmPhotonStats().accepted += nAccepted;
    }

    void SppmGridTimeNs(int step, double ns);

    // Scoped accumulator for one BuildSpheres sub-step.
    class SppmGridTimer
    {
    public:
        explicit SppmGridTimer(int step);
        ~SppmGridTimer();
        SppmGridTimer(const SppmGridTimer &) = delete;
        SppmGridTimer &operator=(const SppmGridTimer &) = delete;

    private:
        int m_step;
        double m_t0;
    };
} // namespace lux2

#else

namespace lux2
{
    inline void SppmGridTimeNs(int, double) {}
    class SppmGridTimer
    {
    public:
        explicit SppmGridTimer(int) {}
    };
    inline PhotonStats &SppmPhotonStats()
    {
        static PhotonStats s;
        return s;
    }
    inline void SppmPhotonFlush() {}
    inline void SppmPhotonPhaseWall(unsigned long long, uint32_t) {}
    inline void SppmPhotonWalkStep(uint32_t) {}
    inline void SppmPhotonVisit(uint32_t) {}
    inline void SppmPhotonAccept(uint32_t) {}
    class SppmPhotonTimer
    {
    public:
        explicit SppmPhotonTimer(uint64_t PhotonStats::*) {}
    };
} // namespace lux2

#endif

#endif // LUX2_CORE_SPATIAL_HASH_GRID_DEBUG_H
