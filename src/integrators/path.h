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
                   const std::string &rrStrategy, bool includeEnvironment,
                   bool directLightSampling, const std::string &lightStrategy,
                   LightMode lightMode = LightMode::MIS,
                   bool equiangular = false)
        : maxDepth_(maxDepth), rrContinueProb_(rrContinueProb),
          rrStrategy_(rrStrategy), includeEnvironment_(includeEnvironment),
          directLightSampling_(directLightSampling),
          lightStrategy_(lightStrategy), lightMode_(lightMode),
          equiangular_(equiangular)
    {
    }

    int
    PassCount() const override
    {
        return 1;
    }

    bool
    SupportsMedia() const override
    {
        return true;
    }

    void Start(const Scene &scene) override;

    // One wavefront per worker run.
    void RenderPixels(const Scene &scene, PixelBlockSource &src, Film &dest,
                      Sampler &sampler, IntegratorWorkerState *ws,
                      uint64_t sampleBasis, uint32_t spp) override;

    // Accessors.
    int
    MaxDepth() const
    {
        return maxDepth_;
    }
    float
    RRContinueProb() const
    {
        return rrContinueProb_;
    }
    const std::string &
    RRStrategy() const
    {
        return rrStrategy_;
    }
    bool
    IncludeEnvironment() const
    {
        return includeEnvironment_;
    }
    bool
    DirectLightSampling() const
    {
        return directLightSampling_;
    }
    const std::string &
    LightStrategy() const
    {
        return lightStrategy_;
    }
    LightMode
    GetLightMode() const
    {
        return lightMode_;
    }
    bool
    Equiangular() const
    {
        return equiangular_;
    }

    static std::shared_ptr<SurfaceIntegrator>
    CreateSurfaceIntegrator(const PluginContext &ctx);

  private:
    int maxDepth_;
    float rrContinueProb_;
    std::string rrStrategy_;
    bool includeEnvironment_;
    bool directLightSampling_;
    std::string lightStrategy_;
    LightMode lightMode_;
    // Equiangular medium sampling.
    bool equiangular_;

    // Light sampling tables.
    std::vector<LightsSamplingStrategy> ls_;

    // Scene derived context is read only during rendering.
    TileCtx ctx_;

    const Scene *scene_ = nullptr;
};

} // namespace lux2

#endif // LUX2_INTEGRATORS_PATH_H
