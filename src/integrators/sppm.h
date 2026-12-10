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

// Stochastic progressive photon mapping.

#ifndef LUX2_INTEGRATORS_SPPM_H
#define LUX2_INTEGRATORS_SPPM_H

#include "core/integrator.h"
#include "core/renderinghints.h"
#include "core/sampler.h"
#include "integrators/debug/integrator_debug.h"
#include "integrators/sppm/sppm_arena.h"
#include "integrators/sppm/sppm_jobs.h"
#include "integrators/sppm/sppm_types.h"
#include "integrators/wavefront/lane/tile_ctx.h"

#include <memory>
#include <string>
#include <vector>

namespace lux2
{
    struct PluginContext;
    class Scene;
    class PixelSampler;

    class SPPMIntegrator : public SurfaceIntegrator
    {
    public:
        explicit SPPMIntegrator(const sppm::Params &p) : m_p(p) {}
        ~SPPMIntegrator() override;

        int PassCount() const override { return 1; }
        bool SupportsMedia() const override { return true; }
        bool WholeFrame() const override { return true; }
        uint64_t PhotonsPerPass() const override
        {
            return m_p.photonsPerPass;
        }

        void Start(const Scene &scene) override;
        void End(const Scene &scene) override;

        // Not used; the driver calls RenderPass because WholeFrame().
        void RenderPixels(const Scene &, PixelBlockSource &, Film &, Sampler &,
                          IntegratorWorkerState *, uint64_t, uint32_t) override;

        // One full iteration.
        void RenderPass(const Scene &scene, Film &dest, Sampler &sampler,
                        uint32_t passIndex, uint64_t sampleBasis) override;

        static std::shared_ptr<SurfaceIntegrator> CreateSurfaceIntegrator(
            const PluginContext &ctx);

    private:
        SpectrumWavelengthsP PassWavelength(uint32_t pass) const;

        // Region A holds eye tiles and the first photon round on one set of
        // persistent workers.
        void EyeAndPhotons(const Scene &, Film &, Sampler &, uint64_t basis,
                           const SpectrumWavelengthsP &sw, uint32_t pass,
                           uint32_t photonEnd);
        // Later photon rounds [begin, end).
        void PhotonRound(uint32_t pass, uint64_t basis,
                         const SpectrumWavelengthsP &sw, uint32_t begin,
                         uint32_t end);
        // Hitpoint gather of the current photon grids into the hit sets.
        void Gather(const SpectrumWavelengthsP &sw, bool accumulate);
        // Seeds radii on the first pass that has hitpoints.
        void SeedRadii(const sppm::Box &boxS, const sppm::Box &boxV,
                       uint64_t nS, uint64_t nV);
        void BuildHitSet(bool vol, uint64_t n, const sppm::Box &box);
        void BuildPhotonGrid(bool vol, uint64_t n, const sppm::Box &box);
        // One worker's share of a photon range.
        void TracePhotons(sppm::WorkerState &ws, const SpectrumWavelengthsP &sw,
                          uint32_t passSeed, sppm::BlockCursor &cur);
        // Fused progressive update + resolve in one sweep over the pixels.
        void UpdateAndResolve(Film &dest, uint32_t pass);

        sppm::Params m_p;
        const Scene *m_scene = nullptr;

        std::vector<LightsSamplingStrategy> m_lsD, m_lsP;
        TileCtx m_ctx; // immutable during a pass

        sppm::Arena m_arena;
        sppm::PassStats m_stats;
        uint32_t m_nValid = 0;        // surface hitpoints this pass
        uint32_t m_nValidV = 0;       // volume hitpoints this pass
        sppm::Box m_boxS, m_boxV;     // hitpoint bboxes this pass
        bool m_arenaStale = true;     // force a fresh arena on the first pass
        bool m_radiusSeeded = false;  // R2 seeded by the first non-empty pass
        bool m_radiusSeededV = false; // R2V seeded by the first volume pass

        // Medium enclosing the camera origin.
        UInt32P m_camMedium = UInt32P(LUX2_MEDIUM_CLEAR);

#ifdef LUX2_SPPM_DEBUG
        // Firefly diagnosis store.
        std::unique_ptr<SppmDiagStore> m_diagStore;
#endif

        // Eye pass traversal order.
        std::shared_ptr<PixelSampler> m_eyePixelSampler;

        // Dedicated ld stream for photons, sized to the pass.
        std::unique_ptr<Sampler> m_photonSampler;
    };

} // namespace lux2

#endif // LUX2_INTEGRATORS_SPPM_H
