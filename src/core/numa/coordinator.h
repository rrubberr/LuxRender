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

#ifndef LUX2_NUMA_COORDINATOR_H
#define LUX2_NUMA_COORDINATOR_H

#include "core/film.h"
#include "core/numa/proto.h"
#include "core/scene.h"
#include "film/fleximage.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <sys/types.h>

namespace lux2
{
    class RenderStatistics;

    // Drives a set of NUMA render workers from the coordinator process.
    class NodeSession
    {
    public:
        NodeSession(SceneDescription &desc, std::string sceneFile,
                    unsigned int nodeCount, unsigned int threadsPerNode,
                    int pinMode, uint64_t seed);
        ~NodeSession();

        NodeSession(const NodeSession &) = delete;
        NodeSession &operator=(const NodeSession &) = delete;

        // Build the filter and master film from the description.
        bool Prepare();

        // Optional statistics object driven by the render loop.
        void SetStats(RenderStatistics *s) { m_stats = s; }

        // Spawn workers, render to halt, combine, write the final image.
        bool Run();

        void Pause();
        void Resume();
        void Abort();
        // Global halttime reached so ask workers to stop cleanly.
        void Halt();
        void Wait();
        bool IsRendering() const { return m_running; }

        Film *GetFilm() { return m_master.get(); }
        // Integrator characteristics for statistics (valid after Prepare()).
        bool WholeFrame() const { return m_integrator && m_integrator->WholeFrame(); }
        uint64_t PhotonsPerPass() const
        {
            return m_integrator ? m_integrator->PhotonsPerPass() : 0;
        }
        void UpdateFramebuffer();
        unsigned char *Framebuffer();
        float *FloatFramebuffer();
        float *AlphaBuffer();

    private:
        struct Worker
        {
            pid_t pid = -1;
            int sock = -1;         // coordinator end of the socketpair
            std::deque<Evt> inbox; // bytes read and classified
            bool ready = false;    // saw Ready
            bool done = false;     // saw RenderDone
            bool failed = false;   // saw Failed or EOF before RenderDone
        };

        enum class PumpResult
        {
            Ok,     // made progress or timed out with no failure
            Failed, // a worker reported Failed or died (EOF)
        };

        bool SpawnAll();
        void Broadcast(Cmd c);
        // Read every readable socket into each worker's inbox.
        PumpResult PumpAll(int timeoutMs);
        bool AllReady() const;
        bool AllDone() const; // every worker done or failed
        bool AnyFailed() const;
        // Every not done worker has a queued SnapshotDone.
        bool AllActiveReplied() const;
        void ClearSnapshotEvents();
        void Teardown();
        void ReapAll();

        // Preview/write tick bookkeeping against the master film's intervals.
        bool DisplayDue() const;
        bool WriteDue() const;
        bool HaltTimeReached() const;
        int NextTickTimeoutMs() const;
        void MarkDisplayed();
        void MarkWritten();
        double ElapsedNow() const;

        SceneDescription &m_desc;
        std::string m_sceneFile;
        unsigned int m_nodeCount;
        unsigned int m_threadsPerNode;
        int m_pinMode;
        uint64_t m_seed;

        std::shared_ptr<Filter> m_filter;
        std::shared_ptr<FlexImageFilm> m_master;
        // Built to report WholeFrame()/PhotonsPerPass() for statistics.
        std::shared_ptr<SurfaceIntegrator> m_integrator;
        bool m_prepared = false;
        RenderStatistics *m_stats = nullptr; // owned by Context2, may be null

        // Guards the master film against concurrent combine (render thread)
        // and framebuffer reads (GUI thread).
        mutable std::mutex m_filmMutex;

        using Clock = std::chrono::steady_clock;
        Clock::time_point m_startTime{};
        double m_lastDisplay = 0.0;
        double m_lastWrite = 0.0;

        int m_ctlFd = -1;
        void *m_ctlMap = nullptr;
        size_t m_ctlBytes = 0;
        int m_filmFd = -1;
        size_t m_filmBytes = 0;
        size_t m_sliceBytes = 0; // page aligned worker slice
        void *m_filmMap = nullptr;
        std::vector<const std::byte *> m_snap; // one per worker

        std::vector<Worker> m_workers;
        bool m_running = false;
        std::atomic<bool> m_aborted{false};
    };

} // namespace lux2

#endif // LUX2_NUMA_COORDINATOR_H
