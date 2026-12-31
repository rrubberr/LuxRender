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

#include "renderers/grouppass.h"

#include "core/film.h"
#include "core/renderer.h"
#include "core/sampler.h"
#include "core/scene.h"

#include <algorithm>
#include <chrono>

namespace lux2
{

void
RunGroupPasses(Renderer &renderer, Scene &scene, SurfaceIntegrator &integrator,
               const std::atomic<bool> *aborted, int round,
               bool decorrelateGroups)
{
    Film &film = scene.GetFilm();
    const int groupCount = scene.LightGroupCount();

    if (groupCount <= 1 && film.GroupConvertIsIdentity(0))
        {
            // Default lightgroup.
            renderer.Render(scene, integrator);
            return;
        }

    class Sampler &sampler = scene.GetSampler();
    const uint64_t baseSeed = sampler.BaseSeed();

    // One wall-clock budget for the whole multi-group render. Each group is
    // capped at remaining_time / groups_remaining.
    double runEnd = 0.0;
    auto steadyNow = [](std::chrono::steady_clock::time_point t)
        {
            return std::chrono::duration<double>(t.time_since_epoch()).count();
        };
    if (film.HaltTime() > 0)
        runEnd = steadyNow(std::chrono::steady_clock::now())
                 + double(film.HaltTime());

    // Count groups that actually hold lights, to divide the budget fairly.
    int groupsRemaining = 0;
    for (int g = 0; g < groupCount; ++g)
        if (scene.GroupHasLights(g))
            ++groupsRemaining;

    for (int g = 0; g < groupCount; ++g)
        {
            if (aborted && aborted->load())
                break; // abort skips remaining passes
            if (!scene.GroupHasLights(g))
                continue; // empty group, no AOV
            if (runEnd > 0.0)
                {
                    const double now = steadyNow(std::chrono::steady_clock::now());
                    // Fair slice!
                    const double slice
                        = groupsRemaining > 0
                              ? (runEnd - now) / double(groupsRemaining)
                              : (runEnd - now);
                    const double groupDeadline = std::min(runEnd, now + slice);
                    film.SetRenderDeadline(groupDeadline);
                }
            --groupsRemaining;
            scene.SetActiveGroup(g);
            film.SetActiveGroup(g);
            // Correlated.
            sampler.SetBaseSeed(decorrelateGroups
                                    ? GroupPassSeed(baseSeed, round, g)
                                    : RoundSeed(baseSeed, round));
            renderer.Render(scene, integrator);
        }
    // Restore the base seed and clear the run deadline.
    sampler.SetBaseSeed(baseSeed);
    film.SetRenderDeadline(0.0);
}

} // namespace lux2
