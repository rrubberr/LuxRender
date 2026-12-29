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

#include "renderers/sppmrenderer.h"

#include "core/error.h"
#include "core/film.h"
#include "core/integrator.h"
#include "core/passclaim.h"
#include "core/register.h"
#include "core/sampler.h"
#include "core/scene.h"
#include "core/threadpool.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>

namespace lux2
{

void
SPPMRenderer::Render(const Scene &scene, SurfaceIntegrator &integrator)
{
    m_state.store(SppmRenderState::Run);

    if (!integrator.WholeFrame())
        {
            LOG(LUX_ERROR, LUX_SYNTAX)
                << "SPPMRenderer requires a full frame surface integrator "
                   "(SurfaceIntegrator \"sppm\").";
            return;
        }

    Film &film = scene.GetFilm();
    const Sampler &protoSampler = scene.GetSampler();

    RenderThreadPool &pool = RenderThreadPool::Get();
    if (pool.Count() == 0)
        pool.Init(0); // default == hardware_concurrency

    const int haltSpp = film.HaltSpp();
    const int haltTime = film.HaltTime();
    const auto startTime = std::chrono::steady_clock::now();

    integrator.Start(scene);

    // One pass == one sample per pixel.
    const double pixelCount = double(film.XCount()) * double(film.YCount());
    std::unique_ptr<Sampler> sampler = protoSampler.Clone();
    pool.RunInArena(
        [&]
            {
                uint32_t wpass = 0;
                while (m_state.load() != SppmRenderState::Terminate)
                    {
                        if (haltTime > 0
                            && std::chrono::duration<double>(
                                   std::chrono::steady_clock::now() - startTime)
                                       .count()
                                   >= double(haltTime))
                            {
                                break;
                            }
                        // Global ticket drives halt and sample identity; the
                        // local pass drives node schedules.
                        const uint64_t ticket = ClaimPass(
                            scene.GetActiveGroup(), uint64_t(wpass));
                        if (haltSpp > 0 && ticket >= uint64_t(haltSpp))
                            break;
                        integrator.RenderPass(scene, film, *sampler, wpass,
                                              ticket);
                        film.AddSampleCount(pixelCount);
                        film.NotePassComplete();
                        ++wpass;
                        // RenderPass has returned, so the film is no longer
                        // being written.
                        if (m_state.load() == SppmRenderState::Pause)
                            {
                                m_parked.store(true, std::memory_order_release);
                                while (m_state.load() == SppmRenderState::Pause)
                                    std::this_thread::sleep_for(
                                        std::chrono::milliseconds(1));
                                m_parked.store(false,
                                               std::memory_order_release);
                            }
                    }
            });
    integrator.End(scene);
    // Halt reached (or terminated), no longer rendering.
    if (m_state.load() != SppmRenderState::Terminate)
        m_state.store(SppmRenderState::Done);
}

std::shared_ptr<Renderer>
SPPMRenderer::CreateRenderer(const PluginContext &ctx)
{
    (void)ctx;
    return std::make_shared<SPPMRenderer>();
}

LUX2_REGISTER_RENDERER(SPPMRenderer, "sppm");

} // namespace lux2
