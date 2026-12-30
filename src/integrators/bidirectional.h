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

#ifndef LUX2_INTEGRATORS_BIDIRECTIONAL_H
#define LUX2_INTEGRATORS_BIDIRECTIONAL_H

#include "core/integrator.h"
#include "core/renderinghints.h"
#include "integrators/debug/integrator_debug.h"
#include "integrators/wavefront/scheduler.h"
#include "integrators/wavefront/types.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace lux2
{

struct PluginContext;
class Scene;

class BidirIntegrator : public SurfaceIntegrator
{
  public:
    BidirIntegrator(int eyeDepth, int lightDepth, int maxDepth,
                    float eyeRRThreshold, float lightRRThreshold, bool debug,
                    const DiagConfig &diagCfg,
                    const std::string &lightStrategy = "one",
                    const std::string &lightPathStrategy = "one",
                    int wfSamples = 128, int wfLightPool = 0,
                    int wfHighWater = 0, int wfMinFill = -1)
        : eyeDepth_(eyeDepth), lightDepth_(lightDepth),
          eyeRRThreshold_(eyeRRThreshold), lightRRThreshold_(lightRRThreshold),
          debug_(debug), diagCfg_(diagCfg), lightStrategy_(lightStrategy),
          lightPathStrategy_(lightPathStrategy),
          wfSamples_(wfSamples < 1 ? 1 : wfSamples), wfLightPool_(wfLightPool),
          wfHighWater_(wfHighWater), wfMinFill_(wfMinFill)
    {
        // Total vertex cap for the O(1) MIS recursion.
        vMax_ = maxDepth >= 0 ? maxDepth : std::max(eyeDepth_, lightDepth_) + 1;
    }

    ~BidirIntegrator() override;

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

    // Worker arena.
    std::unique_ptr<IntegratorWorkerState> NewWorkerState() const override;

    // Flush and free the debug buffers.
    void End(const Scene &scene) override;

    // Accessors.
    int
    EyeDepth() const
    {
        return eyeDepth_;
    }
    int
    LightDepth() const
    {
        return lightDepth_;
    }
    bool
    Debug() const
    {
        return debug_;
    }
    const std::string &
    LightStrategy() const
    {
        return lightStrategy_;
    }
    const std::string &
    LightPathStrategy() const
    {
        return lightPathStrategy_;
    }

    static std::shared_ptr<SurfaceIntegrator>
    CreateSurfaceIntegrator(const PluginContext &ctx);

  protected:
    // Worker state with derived data.
    const std::vector<LightsSamplingStrategy> &
    LsD() const
    {
        return lsD_;
    }

    int eyeDepth_;
    int lightDepth_;
    float eyeRRThreshold_;
    float lightRRThreshold_;
    bool debug_;
    std::string lightStrategy_;
    std::string lightPathStrategy_;

    // Wavefront pool sizing where wfLightPool/wfHighWater 0 means
    // derive from wfSamples = (light = Ns*nT, high-water = 2*Ns).
    int wfSamples_;
    int wfLightPool_;
    int wfHighWater_;
    // Minimum queued items before a connector packet is dispatched.
    int wfMinFill_;

    // Light sampling tables.
    std::vector<LightsSamplingStrategy> lsD_;
    std::vector<LightsSamplingStrategy> lsP_;

    // Total vertex cap.
    int vMax_ = 9;

    const Scene *scene_ = nullptr;
    // So diagnostics cannot flood the log.
    std::atomic<bool> warnedLights_{ false };
#ifdef LUX2_INTEGRATOR_DEBUG
    std::atomic<bool> densityChecked_{ false };
#endif

    DiagConfig diagCfg_;
#ifdef LUX2_INTEGRATOR_DEBUG
    // Diagnostic tallies and firefly heap.
    std::unique_ptr<BidirDiagStore> diagStore_;
#endif
};

} // namespace lux2

#endif // LUX2_INTEGRATORS_BIDIRECTIONAL_H
