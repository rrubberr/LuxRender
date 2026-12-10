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

#include "integrators/debug/integrator_debug.h"
#include "integrators/consumers/path_consumer.h"
#include "integrators/path.h"

#include "integrators/wavefront/lane/jobs.h"
#include "integrators/wavefront/lane/keys.h"
#include "integrators/wavefront/lane/lane_core.h"
#include "integrators/wavefront/lane/retire.h"
#include "integrators/wavefront/lane/sampler_source.h"
#include "integrators/wavefront/lane/tile_ctx.h"

#include "core/dynload.h"
#include "core/register.h"
#include "core/scene.h"

#include <enoki/array.h>

namespace lux2
{
    void PathIntegrator::Start(const Scene &scene)
    {
        m_scene = &scene;
        // Build light sampling tables once per group.
        m_ls.clear();
        const int tableGroups = std::max(1, scene.LightGroupCount());
        for (int g = 0; g < tableGroups; ++g)
            m_ls.push_back(CreateLightsSamplingStrategy(m_lightStrategy,
                                                        scene.GroupLights(g), g, scene));

        // Scene derived context for the active group is read only while rendering.
        TileCtxOptions opts;
        opts.prebuiltD = &m_ls;
        BuildTileCtx(scene, opts, m_ctx);
    }

    namespace
    {
        // Run the wavefront until `jobs` is exhausted.
        template <class CursorT>
        void RunPathLanes(const Camera &camera, const TileCtx &ctx,
                          const PathConfig &cfg, Sampler &sampler,
                          CursorT &jobs, Film &dest, uint64_t sampleBasis)
        {
            PathConsumer cons(ctx, cfg);
            PathLanes &st = cons.Tail();
            // All lanes start dead.
            st.core.alive = MaskP(false);
            st.prevIsMedium = MaskP(false);
            st.prevRecvHasN = MaskP(true);

            RetireBuffer retire;

            RefillLanes(st, &camera, sampler, jobs, sampleBasis, 1);
            while (any(st.core.alive))
            {
                OccupancyStep(enoki::count(st.core.alive));
                const MaskP before = st.core.alive;

                // One transport step advance, estimator hooks.
                Event ev = Advance<Dir::Eye>(ctx, st.core, cons, st.core.alive);
                cons.OnEvent(st.core, ev);
                cons.OnVertex(
                    SamplerSource{sampler, st.core.seed, st.core.sampleIdx},
                    st.core, ev);
                cons.Survival(st.core);
                cons.PostVertex(st.core, ev);

                // Paths that retired this bounce.
                const MaskP finished = before && !st.core.alive;
                if (any(finished))
                {
                    retire.Push({st.x, st.y, st.alpha, st.camWeight, st.L,
                                 st.core.sw.w},
                                finished);
                    retire.Flush(dest, false);
                }
                // Refill the packet from the job queue.
                RefillLanes(st, &camera, sampler, jobs, sampleBasis);
            }
            retire.Flush(dest, true);
        }

        PathConfig MakePathConfig(int maxDepth, const std::string &rrStrategy,
                                  float rrContinueProb, bool includeEnv,
                                  bool directLightSampling,
                                  PathIntegrator::LightMode lightMode)
        {
            using LightMode = PathIntegrator::LightMode;
            PathConfig cfg;
            cfg.FULL_MIS = (lightMode == LightMode::MIS);
            cfg.NEE = (lightMode != LightMode::BSDF) && directLightSampling;
            cfg.includeEnv = includeEnv;
            cfg.maxDepth = maxDepth;
            cfg.rrEfficiency = (rrStrategy == "efficiency");
            cfg.rrProb = FloatP(rrContinueProb);
            return cfg;
        }
    } // namespace

    void PathIntegrator::RenderPixels(const Scene &scene, PixelBlockSource &src,
                                     Film &dest, Sampler &sampler,
                                     IntegratorWorkerState *ws,
                                     uint64_t sampleBasis, uint32_t spp)
    {
        (void)ws;
        const Camera &camera = scene.GetCamera();
        OccupancyBegin();

        const PathConfig cfg =
            MakePathConfig(m_maxDepth, m_rrStrategy, m_rrContinueProb,
                           m_includeEnvironment, m_directLightSampling,
                           m_lightMode);
        PixelBlockJobs jobs(src, spp);
        RunPathLanes(camera, m_ctx, cfg, sampler, jobs, dest, sampleBasis);
        OccupancyRunEnd("path", unsigned(PACKET_WIDTH));
    }

    std::shared_ptr<SurfaceIntegrator> PathIntegrator::CreateSurfaceIntegrator(
        const PluginContext &ctx)
    {
        const ParamSet &params = ctx.Params();
        int maxDepth = params.FindOneInt("maxdepth", 8);
        if (maxDepth > MAX_DEPTH)
        {
            LOG(LUX_ERROR, LUX_SYNTAX)
                << "Path: maxdepth capped at " << MAX_DEPTH
                << " (requested " << maxDepth << ")";
            maxDepth = MAX_DEPTH;
        }
        const float rrContinueProb =
            params.FindOneFloat("rrcontinueprob", 0.65f);
        const std::string rrStrategy =
            params.FindOneString("rrstrategy", "efficiency");
        const bool includeEnvironment =
            params.FindOneBool("includeenvironment", true);
        const bool directLightSampling =
            params.FindOneBool("directlightsampling", true);
        // Debug estimator selection: "mis" (default), "nee", or "bsdf".
        const std::string lightModeStr =
            params.FindOneString("lightmode", "mis");
        PathIntegrator::LightMode lightMode = PathIntegrator::LightMode::MIS;
        if (lightModeStr == "nee")
            lightMode = PathIntegrator::LightMode::NEE;
        else if (lightModeStr == "bsdf")
            lightMode = PathIntegrator::LightMode::BSDF;
        // Light sampling strategy.
        const std::string lightStrategy =
            params.FindOneString("lightstrategy", "one");

        return std::make_shared<PathIntegrator>(
            maxDepth, rrContinueProb, rrStrategy,
            includeEnvironment, directLightSampling, lightStrategy, lightMode);
    }

    LUX2_REGISTER_SURFACE_INTEGRATOR(PathIntegrator, "path");

} // namespace lux2
