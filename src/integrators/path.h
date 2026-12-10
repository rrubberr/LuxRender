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

#ifndef LUX2_INTEGRATORS_PATH_H
#define LUX2_INTEGRATORS_PATH_H

#include "core/color/color.h"
#include "core/integrator.h"
#include "core/renderinghints.h"
#include "integrators/wavefront/lane/tile_ctx.h"

#include <memory>
#include <string>
#include <vector>

namespace lux2
{

    struct PluginContext;
    class Scene;

    // Eye only path tracer.
    class PathIntegrator : public SurfaceIntegrator
    {
    public:
        // Transport estimator selection (debug):
        enum class LightMode
        {
            MIS,
            NEE,
            BSDF
        };

        PathIntegrator(int maxDepth, float rrContinueProb,
                       const std::string &rrStrategy,
                       bool includeEnvironment, bool directLightSampling,
                       const std::string &lightStrategy,
                       LightMode lightMode = LightMode::MIS)
            : m_maxDepth(maxDepth),
              m_rrContinueProb(rrContinueProb),
              m_rrStrategy(rrStrategy),
              m_includeEnvironment(includeEnvironment),
              m_directLightSampling(directLightSampling),
              m_lightStrategy(lightStrategy),
              m_lightMode(lightMode) {}

        int PassCount() const override { return 1; }

        bool SupportsMedia() const override { return true; }

        void Start(const Scene &scene) override;

        // One wavefront per worker run.
        void RenderPixels(const Scene &scene, PixelBlockSource &src,
                          Film &dest, Sampler &sampler,
                          IntegratorWorkerState *ws,
                          uint64_t sampleBasis, uint32_t spp) override;

        // Accessors.
        int MaxDepth() const { return m_maxDepth; }
        float RRContinueProb() const { return m_rrContinueProb; }
        const std::string &RRStrategy() const { return m_rrStrategy; }
        bool IncludeEnvironment() const { return m_includeEnvironment; }
        bool DirectLightSampling() const { return m_directLightSampling; }
        const std::string &LightStrategy() const { return m_lightStrategy; }
        LightMode GetLightMode() const { return m_lightMode; }

        static std::shared_ptr<SurfaceIntegrator> CreateSurfaceIntegrator(
            const PluginContext &ctx);

    private:
        int m_maxDepth;
        float m_rrContinueProb;
        std::string m_rrStrategy;
        bool m_includeEnvironment;
        bool m_directLightSampling;
        std::string m_lightStrategy;
        LightMode m_lightMode;

        // Light sampling tables.
        std::vector<LightsSamplingStrategy> m_ls;

        // Scene derived context is read only during rendering.
        TileCtx m_ctx;

        const Scene *m_scene = nullptr;
    };

} // namespace lux2

#endif // LUX2_INTEGRATORS_PATH_H
