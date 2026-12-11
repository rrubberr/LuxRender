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
        class ConnFifo
        {
        public:
            void Push(const ConnItem &it)
            {
                m_q.push(it);
                ++m_items;
            }

            bool Empty() const { return m_items == 0u; }
            uint32_t Size() const { return m_items; }
            void Clear()
            {
                m_q.clear();
                m_items = 0u;
            }

            // Pop up to PACKET_WIDTH items in FIFO order into the arrays.
            uint32_t Fill(UInt32P &ePath, UInt32P &lPath, UInt32P &sample,
                          UInt32P &slot, Int32P &t, Int32P &s)
            {
                alignas(64) uint32_t eA[PACKET_WIDTH], lA[PACKET_WIDTH],
                    sA[PACKET_WIDTH], slA[PACKET_WIDTH];
                alignas(64) int32_t tA[PACKET_WIDTH], stA[PACKET_WIDTH];
                uint32_t k = 0;
                while (!m_q.empty() && k < PACKET_WIDTH)
                {
                    const ConnItem it = m_q.pop();
                    eA[k] = it.ePath;
                    lA[k] = it.lPath;
                    sA[k] = it.sample;
                    slA[k] = it.slot;
                    tA[k] = it.t;
                    stA[k] = it.s;
                    ++k;
                }
                m_items -= k;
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
            Ring<ConnItem> m_q;
            uint32_t m_items = 0u;
        };

        // Sample/path lifecycle.
        struct Scheduler
        {
            SampleTable &tbl;
            const PathStore &eyePs;
            const PathStore &lightPs;

            ConnFifo gen;

            // Only (t,s) with s + t <= vMax are queued.
            uint32_t vMax = 9u;

            // Vertex count per path.
            std::vector<uint32_t> eyeN;

            // Admission gate.
            std::vector<uint32_t> queuedCount;
            uint32_t gateSamples = 0u;

            // Samples whose eye path is done and still owe light paths
            // (nextLight < nT).
            Ring<uint32_t> lightReady;

            Scheduler(SampleTable &t, const PathStore &ePs, const PathStore &lPs)
                : tbl(t), eyePs(ePs), lightPs(lPs)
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
                // Settle the Gen token.
                CompleteWork(sample, 1u);
            }

            void OnLightDone(uint32_t sample, uint32_t path, uint32_t j)
            {
                tbl.SetLightDone(sample, j);
                const uint32_t nL = lightPs.n[path];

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

            void PushItem(ConnFifo &q, const ConnItem &it)
            {
                q.Push(it);
                if (queuedCount[it.sample]++ == 0u)
                    ++gateSamples;
            }

            // Enqueue the general connections of one pair: t >= 2, s >= 2,
            // s + t <= vMax.
            void EmitGen(uint32_t sample, uint32_t ePath, uint32_t lPath,
                         uint32_t j, uint32_t nE, uint32_t nL)
            {
                const uint32_t tMax = std::min<uint32_t>(nE, vMax - 2u);
                const bool ok = nE >= 2u && nL >= 2u && tMax >= 2u;
                uint32_t cnt = 0u;
                if (ok)
                    for (uint32_t t = 2; t <= tMax; ++t)
                    {
                        const uint32_t sMax =
                            std::min<uint32_t>(nL, vMax - t);
                        if (sMax >= 2u)
                            cnt += sMax - 1u;
                    }
                WfStatPair(nE, nL);
                ReserveItems(sample, cnt);
                if (!ok)
                    return;
                const uint32_t sl = slotOf(sample, j);
                for (uint32_t t = 2; t <= tMax; ++t)
                {
                    const uint32_t sMax = std::min<uint32_t>(nL, vMax - t);
                    for (uint32_t s = 2; s <= sMax; ++s)
                        PushItem(gen, {ePath, lPath, sample, sl, int32_t(t),
                                       int32_t(s)});
                }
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
