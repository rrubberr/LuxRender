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
    void
    SetStats(RenderStatistics *s)
    {
        stats_ = s;
    }

    // Spawn workers, render to halt, combine, write the final image.
    bool Run();

    void Pause();
    void Resume();
    void Abort();
    // Global halttime reached so ask workers to stop cleanly.
    void Halt();
    bool
    IsRendering() const
    {
        return running_;
    }

    Film *
    GetFilm()
    {
        return master_.get();
    }
    // Integrator characteristics for statistics (valid after Prepare()).
    bool
    WholeFrame() const
    {
        return integrator_ && integrator_->WholeFrame();
    }
    uint64_t
    PhotonsPerPass() const
    {
        return integrator_ ? integrator_->PhotonsPerPass() : 0;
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

    SceneDescription &desc_;
    std::string sceneFile_;
    unsigned int nodeCount_;
    unsigned int threadsPerNode_;
    int pinMode_;
    uint64_t seed_;

    std::shared_ptr<Filter> filter_;
    std::shared_ptr<FlexImageFilm> master_;
    // Built to report WholeFrame()/PhotonsPerPass() for statistics.
    std::shared_ptr<SurfaceIntegrator> integrator_;
    // Read the per-pass batch (SampleCount) for pass counter seeding on resume.
    std::shared_ptr<Sampler> samplerProto_;
    bool prepared_ = false;
    RenderStatistics *stats_ = nullptr; // owned by Context2, may be null

    // Guards the master film against concurrent combine (render thread)
    // and framebuffer reads (GUI thread).
    mutable std::mutex filmMutex_;

    using Clock = std::chrono::steady_clock;
    Clock::time_point startTime_{};
    double lastDisplay_ = 0.0;
    double lastWrite_ = 0.0;

    int ctlFd_ = -1;
    void *ctlMap_ = nullptr;
    size_t ctlBytes_ = 0;
    int filmFd_ = -1;
    size_t sliceBytes_ = 0; // page aligned worker slice
    void *filmMap_ = nullptr;
    std::vector<const std::byte *> snap_; // one per worker

    std::vector<Worker> workers_;
    bool running_ = false;
    std::atomic<bool> aborted_{ false };
};

} // namespace lux2

#endif // LUX2_NUMA_COORDINATOR_H
