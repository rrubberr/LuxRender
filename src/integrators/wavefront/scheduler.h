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

// Wavefront scheduler.

#ifndef LUX2_INTEGRATORS_WF_SCHEDULER_H
#define LUX2_INTEGRATORS_WF_SCHEDULER_H

#include "integrators/debug/integrator_debug.h"
#include "integrators/wavefront/sample_table.h"
#include "integrators/wavefront/storage.h"

#include "core/math/vecp.h"

#include <enoki/array.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <vector>

namespace lux2
{
    namespace wf
    {
        enum class PathKind
        {
            Eye,
            Light
        };

        // One connection waiting in a ready queue.
        struct ConnItem
        {
            uint32_t ePath, lPath, sample, slot;
            int32_t t, s;
        };

        // Quantize an MIS loop trip count into levels.
        constexpr int kMisLevels = 8;
        inline int MisLevel(int v)
        {
            if (v <= 0)
                return 0;
            if (v <= 4)
                return v; // 1,2,3,4 exact
            if (v <= 6)
                return 5;
            if (v <= 9)
                return 6;
            return 7;
        }

        // Per-tile [t][s] -> bin lookup.
        struct MisBinTable
        {
            static constexpr int kBins = kMisLevels * kMisLevels; // 64
            uint8_t bin[(MAX_DEPTH + 1) * (MAX_DEPTH + 1)];
            // neigh[b] lists all bins ordered by distance in
            // (level_i, level_j), b first.
            uint8_t neigh[kBins][kBins];

            void Build(int eyeDepth, int lightDepth)
            {
                constexpr int minEye = 1;
                for (int t = 0; t <= MAX_DEPTH; ++t)
                {
                    for (int s = 0; s <= MAX_DEPTH; ++s)
                    {
                        const int iMax = std::min(
                            t - minEye, lightDepth - std::min(lightDepth, s));
                        const int jMax =
                            std::min(s, eyeDepth - std::min(eyeDepth, t));
                        bin[t * (MAX_DEPTH + 1) + s] =
                            uint8_t(MisLevel(iMax) * kMisLevels +
                                    MisLevel(jMax));
                    }
                }
                for (int b = 0; b < kBins; ++b)
                {
                    const int bi = b / kMisLevels, bj = b % kMisLevels;
                    // Sort bin indices by distance to b.
                    uint8_t *ord = neigh[b];
                    for (int k = 0; k < kBins; ++k)
                        ord[k] = uint8_t(k);
                    std::sort(ord, ord + kBins, [&](uint8_t x, uint8_t y)
                              {
                                  const int dx =
                                      std::abs(x / kMisLevels - bi) +
                                      std::abs(x % kMisLevels - bj);
                                  const int dy =
                                      std::abs(y / kMisLevels - bi) +
                                      std::abs(y % kMisLevels - bj);
                                  if (dx != dy)
                                      return dx < dy;
                                  return x < y; });
                }
            }

            int At(int t, int s) const
            {
                if (t < 0)
                    t = 0;
                if (t > MAX_DEPTH)
                    t = MAX_DEPTH;
                if (s < 0)
                    s = 0;
                if (s > MAX_DEPTH)
                    s = MAX_DEPTH;
                return bin[t * (MAX_DEPTH + 1) + s];
            }
        };

        // Pow2 ring buffer.
        template <class T>
        class Ring
        {
          public:
            Ring() : b(64) {}

            uint32_t size() const { return n; }
            bool empty() const { return n == 0u; }
            void clear() { head = 0u, n = 0u; }

            void push(const T &x)
            {
                if (n == b.size())
                    grow();
                b[(head + n++) & (b.size() - 1)] = x;
            }
            T pop()
            {
                T x = b[head];
                head = (head + 1) & (b.size() - 1);
                --n;
                return x;
            }

          private:
            void grow()
            {
                std::vector<T> nb(b.empty() ? 64u : b.size() * 2u);
                for (uint32_t i = 0; i < n; ++i)
                    nb[i] = b[(head + i) & (b.size() - 1)];
                b.swap(nb);
                head = 0u;
            }

            std::vector<T> b;
            uint32_t head = 0u, n = 0u;
        };

        // Ready queue.
        class ConnQueues
        {
        public:
            static constexpr int kBins = MisBinTable::kBins;
            static_assert(kBins == 64, "ready mask is a uint64_t");

            explicit ConnQueues(const MisBinTable *tbl) : m_tbl(tbl) {}

            // Reorder each filled packet by (ePath, lPath).
            void SetSortByPath(bool on) { m_sortByPath = on; }

            // A bin is "ready" once it holds at least minFill items.
            void SetMinFill(uint32_t m) { m_minFill = m; }

            void Push(const ConnItem &it)
            {
                const int b = m_tbl->At(it.t, it.s);
                m_bins[b].push(it);
                if (++m_binN[b] >= m_minFill)
                    m_ready |= 1ull << b;
                ++m_items;
            }

            bool Empty() const { return m_items == 0u; }
            uint32_t Size() const { return m_items; }
            uint32_t BinSize(int b) const { return m_binN[b]; }

            // Bin with the most items.
            int FullestBin() const
            {
                int best = -1;
                uint32_t bestN = 0;
                for (int b = 0; b < kBins; ++b)
                    if (m_binN[b] > bestN)
                    {
                        bestN = m_binN[b];
                        best = b;
                    }
                return best;
            }

            // Fullest bin among those with >= minFill items.
            int FullestReadyBin() const
            {
                int best = -1;
                uint32_t bestN = 0;
                for (uint64_t m = m_ready; m; m &= m - 1)
                {
                    const int b = __builtin_ctzll(m);
                    if (m_binN[b] > bestN)
                    {
                        bestN = m_binN[b];
                        best = b;
                    }
                }
                return best;
            }

            // Fill up to PACKET_WIDTH items into the packet arrays.
            uint32_t Fill(int primary, UInt32P &ePath, UInt32P &lPath,
                          UInt32P &sample, UInt32P &slot, Int32P &t, Int32P &s,
                          bool topUp)
            {
                alignas(64) uint32_t eA[PACKET_WIDTH], lA[PACKET_WIDTH],
                    sA[PACKET_WIDTH], slA[PACKET_WIDTH];
                alignas(64) int32_t tA[PACKET_WIDTH], stA[PACKET_WIDTH];
                const int nOrd = topUp ? kBins : 1;
                const uint8_t *ord = m_tbl->neigh[primary];
                uint32_t k = 0;
                for (int oi = 0; oi < nOrd && k < PACKET_WIDTH; ++oi)
                {
                    const int b = ord[oi];
                    Ring<ConnItem> &q = m_bins[b];
                    uint32_t popped = 0u;
                    while (!q.empty() && k < PACKET_WIDTH)
                    {
                        const ConnItem it = q.pop();
                        eA[k] = it.ePath;
                        lA[k] = it.lPath;
                        sA[k] = it.sample;
                        slA[k] = it.slot;
                        tA[k] = it.t;
                        stA[k] = it.s;
                        ++k;
                        ++popped;
                    }
                    if (popped)
                        SetSize(b, q.size());
                }
                m_items -= k;
                if (m_sortByPath && k > 1u)
                {
                    uint32_t ord[PACKET_WIDTH];
                    for (uint32_t i = 0; i < k; ++i)
                        ord[i] = i;
                    std::sort(ord, ord + k, [&](uint32_t a, uint32_t b)
                              {
                                  return eA[a] != eA[b] ? eA[a] < eA[b]
                                                        : lA[a] < lA[b];
                              });
                    alignas(64) uint32_t eT[PACKET_WIDTH], lT[PACKET_WIDTH],
                        sT[PACKET_WIDTH], slT[PACKET_WIDTH];
                    alignas(64) int32_t tT[PACKET_WIDTH], stT[PACKET_WIDTH];
                    for (uint32_t i = 0; i < k; ++i)
                    {
                        const uint32_t j = ord[i];
                        eT[i] = eA[j];
                        lT[i] = lA[j];
                        sT[i] = sA[j];
                        slT[i] = slA[j];
                        tT[i] = tA[j];
                        stT[i] = stA[j];
                    }
                    for (uint32_t i = 0; i < k; ++i)
                    {
                        eA[i] = eT[i];
                        lA[i] = lT[i];
                        sA[i] = sT[i];
                        slA[i] = slT[i];
                        tA[i] = tT[i];
                        stA[i] = stT[i];
                    }
                }
                for (uint32_t i = k; i < PACKET_WIDTH; ++i)
                {
                    eA[i] = lA[i] = sA[i] = slA[i] = 0u;
                    tA[i] = stA[i] = 0;
                }
                ePath = enoki::load_unaligned<UInt32P>(eA);
                lPath = enoki::load_unaligned<UInt32P>(lA);
                sample = enoki::load_unaligned<UInt32P>(sA);
                slot = enoki::load_unaligned<UInt32P>(slA);
                t = enoki::load_unaligned<Int32P>(tA);
                s = enoki::load_unaligned<Int32P>(stA);
                return k;
            }

        private:
            // Record that bin `b` now holds `n` items and refresh its ready bit.
            void SetSize(int b, uint32_t n)
            {
                m_binN[b] = n;
                if (n >= m_minFill)
                    m_ready |= 1ull << b;
                else
                    m_ready &= ~(1ull << b);
            }

            Ring<ConnItem> m_bins[kBins];
            const MisBinTable *m_tbl = nullptr;
            bool m_sortByPath = false;
            uint32_t m_items = 0u;
            // Bin occupancy.
            uint32_t m_binN[kBins] = {0u};
            // Bit b set while bin b holds >= m_minFill items.
            uint64_t m_ready = 0ull;
            uint32_t m_minFill = uint32_t(PACKET_WIDTH);
        };

        // Sample/path lifecycle.
        struct Scheduler
        {
            SampleTable &tbl;
            const PathStore &eyePs;
            const PathStore &lightPs;

            const MisBinTable &bins;
            ConnQueues gen, nee, camNee, cam;

            // Vertex count per path.
            std::vector<uint32_t> eyeN;

            // Admission gate.
            std::vector<uint32_t> queuedCount;
            uint32_t gateSamples = 0u;

            // Samples whose eye path is done and still owe light paths
            // (nextLight < nT).
            Ring<uint32_t> lightReady;

            Scheduler(SampleTable &t, const PathStore &ePs, const PathStore &lPs,
                      const MisBinTable &bins_)
                : tbl(t), eyePs(ePs), lightPs(lPs),
                  bins(bins_), gen(&bins_), nee(&bins_), camNee(&bins_),
                  cam(&bins_)
            {
                eyeN.assign(ePs.n.size(), 0u);
                queuedCount.assign(tbl.x.size(), 0u);
            }

            // Route the work a drained path unblocks.
            void OnEyeDone(uint32_t sample, uint32_t path)
            {
                tbl.eyePath[sample] = path;
                tbl.eyeDone[sample] = 1u;
                eyeN[path] = eyePs.n[path];
                const uint32_t nE = eyePs.n[path];

                // The eye path is done, so this sample can now spawn light
                // paths. Enqueue it if any remain (nT == 0 never spawns).
                if (tbl.nextLight[sample] < tbl.nT)
                    lightReady.push(sample);

                // NEE instance.
                const uint32_t nCnt = nE >= 2u ? (nE - 1u) : 0u;
                ReserveItems(sample, nCnt);
                for (uint32_t k = 0; k < nCnt; ++k)
                    PushItem(nee, {path, 0u, sample, 0u, int32_t(2 + k), 1});

                // Direct light sampling from the camera vertex.
                PushItem(camNee, {path, 0u, sample, 0u, 1, 1});

                for (uint32_t j = 0; j < tbl.nT; ++j)
                {
                    if (!tbl.LightDone(sample, j))
                        continue;
                    const uint32_t lp = tbl.LightPath(sample, j);
                    // A cancelled entry has no path and already had
                    // its Gen settled in CancelLight, skip.
                    if (lp == LUX_INVALID_PATH)
                        continue;
                    EmitGen(sample, path, lp, j, nE, lightPs.n[lp]);
                }
            }

            // A light list entry that cannot spawn!
            void CancelLight(uint32_t sample, uint32_t j)
            {
                tbl.SetLightDone(sample, j);
                // Settle Gen and Cam tokens.
                CompleteWork(sample, 2u);
            }

            void OnLightDone(uint32_t sample, uint32_t path, uint32_t j)
            {
                tbl.SetLightDone(sample, j);
                const uint32_t nL = lightPs.n[path];

                // Connect each light vertex to the camera.
                {
                    const uint32_t cCnt = nL >= 1u ? nL : 0u;
                    ReserveItems(sample, cCnt);
                    for (uint32_t k = 0; k < cCnt; ++k)
                        PushItem(cam, {0u, path, sample, 0u, 1, int32_t(1 + k)});
                }

                if (tbl.eyeDone[sample])
                    EmitGen(sample, tbl.eyePath[sample], path, j,
                            eyePs.n[tbl.eyePath[sample]], nL);
            }

            // Dispatch.
            void OnPathDone(PathKind k, uint32_t sample, uint32_t path)
            {
                if (k == PathKind::Eye)
                    OnEyeDone(sample, path);
                else
                    OnLightDone(sample, path, IndexOf(sample, path));
            }

            // Samples whose pending reached 0, awaiting retire.
            std::vector<uint32_t> retireQueue;

            // Decrement a sample's work count; on reaching 0 queue
            // retire and return true.
            bool CompleteWork(uint32_t sample, uint32_t n = 1)
            {
#ifdef LUX2_INTEGRATOR_DEBUG
                if (tbl.pending[sample] < n)
                    fprintf(stderr,
                            "[WFSTAT] pending underflow s=%u have=%u n=%u\n",
                            sample, tbl.pending[sample], n);
#endif
                tbl.pending[sample] -= n;
                if (tbl.pending[sample] == 0u)
                {
                    retireQueue.push_back(sample);
                    return true;
                }
                return false;
            }

            // One lane finished.
            void CompleteItem(uint32_t sample)
            {
                if (queuedCount[sample] > 0u && --queuedCount[sample] == 0u)
                    --gateSamples;
                CompleteWork(sample, 1u);
            }

        private:
            // Expand one reserved token into `count` queued items.
            void ReserveItems(uint32_t sample, uint32_t count)
            {
                if (count == 0u)
                    CompleteWork(sample, 1u);
                else
                    tbl.pending[sample] += count - 1u;
            }

            void PushItem(ConnQueues &q, const ConnItem &it)
            {
                q.Push(it);
                if (queuedCount[it.sample]++ == 0u)
                    ++gateSamples;
            }

            // Enqueue the (nE-1)*nL general connections of one pair.
            void EmitGen(uint32_t sample, uint32_t ePath, uint32_t lPath,
                         uint32_t j, uint32_t nE, uint32_t nL)
            {
                const bool ok = nE >= 2u && nL >= 1u;
                const uint32_t cnt = ok ? (nE - 1u) * nL : 0u;
                WfStatPair(nE, nL);
                ReserveItems(sample, cnt);
                if (!ok)
                    return;
                const uint32_t sl = slotOf(sample, j);
                for (uint32_t t = 2; t <= nE; ++t)
                    for (uint32_t s = 1; s <= nL; ++s)
                        PushItem(gen, {ePath, lPath, sample, sl, int32_t(t),
                                       int32_t(s)});
            }

            // The light slot stored for list entry j.
            uint32_t slotOf(uint32_t /*sample*/, uint32_t j) const { return j; }

            // Find the list index j whose stored path id == path (nT is small).
            uint32_t IndexOf(uint32_t sample, uint32_t path) const
            {
                for (uint32_t j = tbl.nT; j-- > 0;)
                    if (tbl.LightPath(sample, j) == path)
                        return j;
                return 0u;
            }
        };

    } // namespace wf
} // namespace lux2

#endif // LUX2_INTEGRATORS_WF_SCHEDULER_H
