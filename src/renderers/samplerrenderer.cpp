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

#include "renderers/samplerrenderer.h"

#include "core/error.h"
#include "core/film.h"
#include "core/integrator.h"
#include "core/passclaim.h"
#include "core/pixelblocksource.h"
#include "core/pixelsampler.h"
#include "core/register.h"
#include "core/sampler.h"
#include "core/scene.h"
#include "core/threadpool.h"
#include "core/tilequeue.h"

#include <tbb/enumerable_thread_specific.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>

namespace lux2
{

namespace
{
// Worker state.
struct WorkerState
{
    std::unique_ptr<Sampler> sampler;
    std::unique_ptr<PixelSampler> pixelSampler;
    std::unique_ptr<IntegratorWorkerState> iws;
};
} // namespace

void
SamplerRenderer::Render(const Scene &scene, SurfaceIntegrator &integrator)
{
    state_.store(RenderState::Run);

    Film &film = scene.GetFilm();
    const Sampler &protoSampler = scene.GetSampler();
    PixelSampler &pixelSampler = scene.GetPixelSampler();

    RenderThreadPool &pool = RenderThreadPool::Get();
    if (pool.Count() == 0)
        pool.Init(0); // default == hardware_concurrency
    const uint32_t nWorkers = std::max(1u, pool.Count());

    if (protoSampler.IsCorrelated())
        LOG(LUX_WARNING, LUX_NOERROR)
            << "SamplerRenderer: correlated sampler in use; the atomic-splat "
               "sink is not implemented yet. Proceeding with per-pixel claims.";

    // One work item is one pixel.
    const uint32_t batch = std::max(1u, protoSampler.SampleCount());
    const Tile fullTile{ film.XStart(), film.YStart(),
                         film.XStart() + film.XCount(),
                         film.YStart() + film.YCount() };
    const uint32_t totalPixels = pixelSampler.TotalPixels(fullTile);
    if (totalPixels == 0)
        {
            state_.store(RenderState::Done);
            return;
        }

    // Halt against the ACTIVE group's target and its own accumulated spp.
    const int haltSpp = film.PerGroupHaltSpp();
    const int haltTime = film.HaltTime();
    const auto startTime = std::chrono::steady_clock::now();
    // Samples per pixel already present in this group (e.g. from a resumed
    // .flm), so a resumed group continues.
    const double startSpp = film.GroupSampleCount(scene.GetActiveGroup());

    // Wall-clock deadline.
    auto steadyNow = [](std::chrono::steady_clock::time_point t)
        {
            return std::chrono::duration<double>(t.time_since_epoch()).count();
        };
    const double deadline
        = film.RenderDeadline() > 0.0
              ? film.RenderDeadline()
              : (haltTime > 0 ? steadyNow(startTime) + double(haltTime) : 0.0);
    auto timeUp = [&]
        {
            return deadline > 0.0
                   && steadyNow(std::chrono::steady_clock::now()) >= deadline;
        };

    // Contiguous global sample range per group.
    const uint64_t groupSampleOffset
        = uint64_t(scene.GetActiveGroup())
          * uint64_t(haltSpp > 0 ? haltSpp : 0);

    integrator.Start(scene);

    // Build each worker slot by cloning the sampler.
    const Sampler *protoSamplerPtr = &protoSampler;
    const PixelSampler *protoPsPtr = &pixelSampler;
    auto makeWorker = [protoSamplerPtr, protoPsPtr]
        {
            WorkerState ws;
            ws.sampler = protoSamplerPtr->Clone();
            ws.pixelSampler = protoPsPtr->Clone();
            return ws;
        };
    tbb::enumerable_thread_specific<WorkerState> ets(makeWorker);

    // Full frame integrators (SPPM) run their own pass loop.
    if (integrator.WholeFrame())
        {
            WorkerState &ws0 = ets.local();
            // One pass == one sample per pixel.
            const double pixelCount
                = double(film.XCount()) * double(film.YCount());
            RenderThreadPool::Get().RunInArena(
                [&]
                    {
                        uint32_t wpass = 0;
                        while (state_.load() != RenderState::Terminate)
                            {
                                if (timeUp())
                                    {
                                        break;
                                    }
                                // Global ticket drives halt and sample
                                // identity; the local pass drives node
                                // schedules.
                                const uint64_t ticket = ClaimPass(
                                    scene.GetActiveGroup(), uint64_t(wpass));
                                // One pass == one sample per pixel.
                                if (haltSpp > 0
                                    && startSpp + double(ticket)
                                           >= double(haltSpp))
                                    break;
                                integrator.RenderPass(scene, film, *ws0.sampler,
                                                      wpass,
                                                      ticket
                                                          + groupSampleOffset);
                                film.AddSampleCount(pixelCount);
                                film.NotePassComplete();
                                ++wpass;
                                // RenderPass has returned, so the film is no
                                // longer being written.
                                if (state_.load() == RenderState::Pause)
                                    {
                                        parked_.store(
                                            true, std::memory_order_release);
                                        while (state_.load()
                                               == RenderState::Pause)
                                            std::this_thread::sleep_for(
                                                std::chrono::milliseconds(1));
                                        parked_.store(
                                            false, std::memory_order_release);
                                    }
                            }
                    });
            integrator.End(scene);
            if (state_.load() != RenderState::Terminate)
                state_.store(RenderState::Done);
            return;
        }

    // Repeat passes until every pixel reaches haltSpp (or haltTime).
    // Workers claim blocks of pixels.
    uint64_t pass = 0;
    uint64_t ticket = 0;
    bool resuming = false;
    PixelBlockShared sh;
    auto haltExpired = [&] { return timeUp(); };
    while (true)
        {
            if (state_.load() == RenderState::Terminate)
                break;
            // Claim a global ticket only when starting a new pass.
            if (!resuming)
                ticket = ClaimPass(scene.GetActiveGroup(), pass);
            if (haltSpp > 0
                && startSpp + double(ticket) * double(batch) >= double(haltSpp))
                break;

            sh.totalPixels = totalPixels;
            sh.spp = batch;
            sh.full = fullTile;
            // ~256 jobs per claim sets both the atomic rate and the tail
            // latency.
            sh.block = std::clamp<uint32_t>(256u / batch, 1u, 64u);
            if (!resuming)
                sh.cursor.store(0, std::memory_order_relaxed);
            // Offset by the group's contiguous range so groups draw distinct
            // slices of one sequence.
            const uint64_t sampleBasis
                = ticket * uint64_t(batch) + groupSampleOffset;
            std::atomic<bool> exhausted{ false };

            auto stop = [&]
                {
                    return state_.load(std::memory_order_relaxed)
                               != RenderState::Run
                           || haltExpired();
                };

            RenderThreadPool::Get().RunInArena(
                [&]
                    {
                        tbb::parallel_for(
                            tbb::blocked_range<uint32_t>(0, nWorkers, 1),
                            [&](const tbb::blocked_range<uint32_t> &)
                                {
                                    WorkerState &ws = ets.local();
                                    if (!ws.iws)
                                        ws.iws = integrator.NewWorkerState();
                                    PixelBlockSource src(
                                        sh, ws.pixelSampler.get(), film, stop);
                                    integrator.RenderPixels(
                                        scene, src, film, *ws.sampler,
                                        ws.iws.get(), sampleBasis, batch);
                                    // Publish after the integrator retired
                                    // everything.
                                    src.Finish();
                                    if (src.Exhausted())
                                        exhausted.store(
                                            true, std::memory_order_relaxed);
                                },
                            tbb::simple_partitioner());
                    });

            // All worker loops returned for this pass.
            if (state_.load() == RenderState::Terminate)
                break;
            resuming = !exhausted.load(std::memory_order_relaxed);
            if (exhausted.load(std::memory_order_relaxed))
                ++pass;
            // Without this the loop re-enters and every worker stops
            // immediately at the block boundary.
            if (haltExpired())
                break;

            // Pause blocks until Resume, then continues the same pass with
            // the cursor where it stopped.
            if (state_.load() == RenderState::Pause)
                {
                    parked_.store(true, std::memory_order_release);
                    while (state_.load() == RenderState::Pause)
                        std::this_thread::sleep_for(
                            std::chrono::milliseconds(1));
                    parked_.store(false, std::memory_order_release);
                }
        } // pass / pause loop

    integrator.End(scene);
    // Halt reached (or terminated): no longer rendering.
    if (state_.load() != RenderState::Terminate)
        state_.store(RenderState::Done);
}

std::shared_ptr<Renderer>
SamplerRenderer::CreateRenderer(const PluginContext &ctx)
{
    (void)ctx;
    return std::make_shared<SamplerRenderer>();
}

LUX2_REGISTER_RENDERER(SamplerRenderer, "sampler");

} // namespace lux2
