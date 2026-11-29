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

// SPPM phase wall time and hashgrid build step timing.

#ifdef LUX2_SPPM_DEBUG

#include "core/spatial/hash_grid_debug.h"
#include "integrators/debug/integrator_debug.h"

#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace lux2
{
    namespace
    {
        double NowNs()
        {
            return std::chrono::duration<double, std::nano>(
                       std::chrono::steady_clock::now().time_since_epoch())
                .count();
        }

        struct SppmStats
        {
            // Pass wall time (ns), reset by SppmPassEnd.
            std::atomic<uint64_t> passNs[SPPM_PH_COUNT]{};
            // Cumulative wall time (ns) across all passes.
            std::atomic<uint64_t> totalNs[SPPM_PH_COUNT]{};
            // Hashgrid build substeps (ns), reset by SppmPassEnd.
            std::atomic<uint64_t> gridNs[SPPM_GRID_COUNT]{};
            std::atomic<uint64_t> gridTotalNs[SPPM_GRID_COUNT]{};

            // Photon breakdown, reset by SppmPassEnd.
            PhotonStats photon{};
            std::atomic<uint64_t> photonPhaseWallCycles{0};
            std::atomic<uint32_t> photonThreads{0};
            // Cumulative photon breakdown.
            PhotonStats photonTotal{};
            // Guards the nonatomic photon.
            std::mutex photonMx;

            // Pass counters, reset by SppmPassEnd.
            std::atomic<uint64_t> hitpoints{0};
            std::atomic<uint64_t> photonsEmitted{0};
            std::atomic<uint64_t> photonsDeposited{0};
            std::atomic<uint64_t> passes{0};

            // Cumulative counters.
            std::atomic<uint64_t> totalHitpoints{0};
            std::atomic<uint64_t> totalDeposited{0};
        };

        SppmStats &Stats()
        {
            static SppmStats s;
            return s;
        }

        const char *PhaseName(int p)
        {
            switch (p)
            {
            case SPPM_PH_INVALIDATE:
                return "invalidate";
            case SPPM_PH_EYE:
                return "eye";
            case SPPM_PH_COMPACT:
                return "compact";
            case SPPM_PH_GRID:
                return "grid";
            case SPPM_PH_PHOTON:
                return "photon";
            case SPPM_PH_UPDATE:
                return "update";
            case SPPM_PH_RESOLVE:
                return "resolve";
            default:
                return "pass";
            }
        }

        const char *GridStepName(int s)
        {
            switch (s)
            {
            case SPPM_GRID_REDUCE:
                return "reduce";
            case SPPM_GRID_PAYLOAD:
                return "payload";
            case SPPM_GRID_EMIT:
                return "emit";
            case SPPM_GRID_SORT:
                return "sort";
            case SPPM_GRID_CELLSTART:
                return "cellStart";
            case SPPM_GRID_BUCKET:
                return "bucket";
            default:
                return "?";
            }
        }

        void DumpAtExit() { SppmDump(); }
    } // namespace

    void SppmTimeNs(int phase, double ns)
    {
        if (phase < 0 || phase >= SPPM_PH_COUNT)
            return;
        const uint64_t v = uint64_t(ns > 0.0 ? ns : 0.0);
        Stats().passNs[phase].fetch_add(v, std::memory_order_relaxed);
        Stats().totalNs[phase].fetch_add(v, std::memory_order_relaxed);
    }

    void SppmGridTimeNs(int step, double ns)
    {
        if (step < 0 || step >= SPPM_GRID_COUNT)
            return;
        const uint64_t v = uint64_t(ns > 0.0 ? ns : 0.0);
        Stats().gridNs[step].fetch_add(v, std::memory_order_relaxed);
        Stats().gridTotalNs[step].fetch_add(v, std::memory_order_relaxed);
    }

    void SppmCountHitpoints(uint32_t n)
    {
        Stats().hitpoints.fetch_add(n, std::memory_order_relaxed);
        Stats().totalHitpoints.fetch_add(n, std::memory_order_relaxed);
    }

    namespace
    {
        // Fold src into dst's fields.
        void AddPhoton(PhotonStats &dst, const PhotonStats &src)
        {
            dst.chunk += src.chunk;
            dst.trace += src.trace;
            dst.deposit += src.deposit;
            dst.visit += src.visit;
            dst.atomics += src.atomics;
            dst.walkIters += src.walkIters;
            dst.candidates += src.candidates;
            dst.visits += src.visits;
            dst.hitLanes += src.hitLanes;
        }
    } // namespace

    void SppmPhotonFlush()
    {
        PhotonStats &tl = SppmPhotonStats();
        SppmStats &s = Stats();
        const std::lock_guard<std::mutex> lk(s.photonMx);
        AddPhoton(s.photon, tl);
        AddPhoton(s.photonTotal, tl);
        tl = PhotonStats{};
    }

    void SppmPhotonPhaseWall(unsigned long long cycles, uint32_t threads)
    {
        Stats().photonPhaseWallCycles.fetch_add(
            uint64_t(cycles), std::memory_order_relaxed);
        Stats().photonThreads.store(threads, std::memory_order_relaxed);
    }

    void SppmCountPhotons(uint64_t emitted, uint64_t deposited)
    {
        Stats().photonsEmitted.fetch_add(emitted, std::memory_order_relaxed);
        Stats().photonsDeposited.fetch_add(deposited,
                                           std::memory_order_relaxed);
        Stats().totalDeposited.fetch_add(deposited, std::memory_order_relaxed);
    }

    SppmTimer::SppmTimer(int phase) : m_phase(phase), m_t0(NowNs()) {}
    SppmTimer::~SppmTimer() { SppmTimeNs(m_phase, NowNs() - m_t0); }

    SppmGridTimer::SppmGridTimer(int step) : m_step(step), m_t0(NowNs()) {}
    SppmGridTimer::~SppmGridTimer()
    {
        SppmGridTimeNs(m_step, NowNs() - m_t0);
    }

    void SppmPassEnd(uint32_t pass)
    {
        SppmStats &s = Stats();
        s.passes.fetch_add(1, std::memory_order_relaxed);

        // Pass wall time is the reference denominator; if the caller
        // did not record it (SPPM_PH_PASS), fall back to the stage sum.
        double passTotal =
            double(s.passNs[SPPM_PH_PASS].load(std::memory_order_relaxed));
        if (passTotal <= 0.0)
        {
            for (int i = 0; i < SPPM_PH_COUNT; ++i)
                if (i != SPPM_PH_PASS)
                    passTotal += double(
                        s.passNs[i].load(std::memory_order_relaxed));
        }

        fprintf(stderr, "[SPPM] pass %u: total=%.1fms", pass,
                passTotal / 1e6);
        for (int i = 0; i < SPPM_PH_COUNT; ++i)
        {
            if (i == SPPM_PH_PASS)
                continue;
            const double v = double(s.passNs[i].load(std::memory_order_relaxed));
            fprintf(stderr, " %s=%.1fms(%.0f%%)", PhaseName(i), v / 1e6,
                    passTotal > 0.0 ? 100.0 * v / passTotal : 0.0);
        }
        fprintf(stderr, "\n");

        // Grid substeps.
        double gridSum = 0.0;
        for (int i = 0; i < SPPM_GRID_COUNT; ++i)
            gridSum += double(s.gridNs[i].load(std::memory_order_relaxed));
        if (gridSum > 0.0)
        {
            fprintf(stderr, "[SPPM]   grid build=%.1fms:", gridSum / 1e6);
            for (int i = 0; i < SPPM_GRID_COUNT; ++i)
            {
                const double v =
                    double(s.gridNs[i].load(std::memory_order_relaxed));
                fprintf(stderr, " %s=%.1fms(%.0f%%)", GridStepName(i), v / 1e6,
                        100.0 * v / gridSum);
            }
            fprintf(stderr, "\n");
        }

        const uint64_t hp = s.hitpoints.load(std::memory_order_relaxed);
        const uint64_t pe = s.photonsEmitted.load(std::memory_order_relaxed);
        const uint64_t pd = s.photonsDeposited.load(std::memory_order_relaxed);
        fprintf(stderr, "[SPPM]   hitpoints=%" PRIu64 " photons=%" PRIu64 " deposited=%" PRIu64 "\n",
                hp, pe, pd);

        // Photon breakdown.
        {
            const std::lock_guard<std::mutex> lk(s.photonMx);
            const PhotonStats &p = s.photon;
            const uint64_t wall =
                s.photonPhaseWallCycles.load(std::memory_order_relaxed);
            const uint32_t nthr =
                s.photonThreads.load(std::memory_order_relaxed);
            // busy = sum(chunk) / (phaseWall * threads).
            const double busy = (wall > 0 && nthr > 0)
                                    ? 100.0 * double(p.chunk) /
                                          (double(wall) * double(nthr))
                                    : 0.0;
            fprintf(stderr,
                    "[SPPM]   photon cyc: chunk=%" PRIu64 " trace=%" PRIu64
                    " deposit=%" PRIu64 " visit=%" PRIu64
                    " atomics=%" PRIu64 "\n",
                    p.chunk, p.trace, p.deposit, p.visit, p.atomics);
            fprintf(stderr,
                    "[SPPM]   photon walk: iters=%" PRIu64
                    " cand=%" PRIu64 " visits=%" PRIu64
                    " hitLanes=%" PRIu64
                    "  (walk=dep-visit %.0f%%, aux+bsdf=visit-atomics %.0f%%,"
                    " atomics %.0f%%, busy %.0f%%, lanes/visit %.2f)\n",
                    p.walkIters, p.candidates, p.visits, p.hitLanes,
                    p.deposit > 0
                        ? 100.0 * double(p.deposit > p.visit ? p.deposit - p.visit : 0) / double(p.deposit)
                        : 0.0,
                    p.visit > 0
                        ? 100.0 * double(p.visit > p.atomics ? p.visit - p.atomics : 0) / double(p.deposit)
                        : 0.0,
                    p.deposit > 0 ? 100.0 * double(p.atomics) / double(p.deposit)
                                  : 0.0,
                    busy,
                    p.visits > 0 ? double(p.hitLanes) / double(p.visits) : 0.0);
        }

        // Reset pass buckets for the next pass.
        for (int i = 0; i < SPPM_PH_COUNT; ++i)
            s.passNs[i].store(0, std::memory_order_relaxed);
        for (int i = 0; i < SPPM_GRID_COUNT; ++i)
            s.gridNs[i].store(0, std::memory_order_relaxed);
        s.hitpoints.store(0, std::memory_order_relaxed);
        s.photonsEmitted.store(0, std::memory_order_relaxed);
        s.photonsDeposited.store(0, std::memory_order_relaxed);
        {
            const std::lock_guard<std::mutex> lk(s.photonMx);
            s.photon = PhotonStats{};
        }
        s.photonPhaseWallCycles.store(0, std::memory_order_relaxed);
        s.photonThreads.store(0, std::memory_order_relaxed);
    }

    void SppmDump()
    {
        static bool dumped = false;
        if (dumped)
            return;
        dumped = true;
        SppmStats &s = Stats();
        const uint64_t passes = s.passes.load(std::memory_order_relaxed);
        if (passes == 0)
            return;

        double total = 0.0;
        for (int i = 0; i < SPPM_PH_COUNT; ++i)
            if (i != SPPM_PH_PASS)
                total += double(s.totalNs[i].load(std::memory_order_relaxed));
        fprintf(stderr, "[SPPM] ===== cumulative over %" PRIu64 " passes (sum=%.2fs) =====\n",
                passes, total / 1e9);
        for (int i = 0; i < SPPM_PH_COUNT; ++i)
        {
            if (i == SPPM_PH_PASS)
                continue;
            const double v =
                double(s.totalNs[i].load(std::memory_order_relaxed));
            fprintf(stderr, "[SPPM] %s=%.2fs(%.1f%%)", PhaseName(i), v / 1e9,
                    total > 0.0 ? 100.0 * v / total : 0.0);
        }
        fprintf(stderr, "\n");

        double gridTotal = 0.0;
        for (int i = 0; i < SPPM_GRID_COUNT; ++i)
            gridTotal +=
                double(s.gridTotalNs[i].load(std::memory_order_relaxed));
        if (gridTotal > 0.0)
        {
            fprintf(stderr, "[SPPM] grid build total=%.2fs:", gridTotal / 1e9);
            for (int i = 0; i < SPPM_GRID_COUNT; ++i)
            {
                const double v =
                    double(s.gridTotalNs[i].load(std::memory_order_relaxed));
                fprintf(stderr, " %s=%.2fs(%.0f%%)", GridStepName(i), v / 1e9,
                        100.0 * v / gridTotal);
            }
            fprintf(stderr, "\n");
        }

        fprintf(stderr, "[SPPM] total hitpoints=%" PRIu64 " deposited=%" PRIu64 "\n",
                s.totalHitpoints.load(std::memory_order_relaxed),
                s.totalDeposited.load(std::memory_order_relaxed));
        {
            const std::lock_guard<std::mutex> lk(s.photonMx);
            const PhotonStats &p = s.photonTotal;
            fprintf(stderr,
                    "[SPPM] photon total cyc: chunk=%" PRIu64
                    " trace=%" PRIu64 " deposit=%" PRIu64
                    " visit=%" PRIu64 " atomics=%" PRIu64
                    " walkIters=%" PRIu64 " cand=%" PRIu64
                    " visits=%" PRIu64 " hitLanes=%" PRIu64 "\n",
                    p.chunk, p.trace, p.deposit, p.visit, p.atomics,
                    p.walkIters, p.candidates, p.visits, p.hitLanes);
        }
    }

    namespace
    {
        struct SppmStatAtExit
        {
            SppmStatAtExit() { atexit(DumpAtExit); }
        };
        const SppmStatAtExit g_sppmStatAtExit;
    } // namespace

} // namespace lux2

#endif // LUX2_SPPM_DEBUG
