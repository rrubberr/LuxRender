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

        void Start(const Scene &scene) override;
        void End(const Scene &scene) override;

        // Not used; the driver calls RenderPass because WholeFrame().
        void RenderTile(const Scene &, const Tile &, Film &, Sampler &,
                        IntegratorWorkerState *, uint64_t, uint32_t) override;

        // One full iteration.
        void RenderPass(const Scene &scene, Film &dest, Sampler &sampler,
                        uint32_t passIndex, uint64_t sampleBasis) override;

        static std::shared_ptr<SurfaceIntegrator> CreateSurfaceIntegrator(
            const PluginContext &ctx);

    private:
        SpectrumWavelengthsP PassWavelength(uint32_t pass) const;
        void EyePhase(const Scene &, Film &, Sampler &, uint64_t basis,
                      const SpectrumWavelengthsP &sw, uint32_t pass);
        void EyeTile(const Scene &, const Tile &, Film &, Sampler &,
                     uint64_t basis, const SpectrumWavelengthsP &sw,
                     const PixelSampler *ps, uint32_t pass);
        void CompactAndInitRadius(uint32_t pass);
        void BuildGrid();
        void PhotonPhase(Sampler &, uint32_t pass, uint64_t basis,
                         const SpectrumWavelengthsP &sw);
        // phi is already XYZ, so no wavelength needed.
        void UpdatePhase(uint32_t pass);
        void ResolveIndirect(Film &dest);

        sppm::Params m_p;
        const Scene *m_scene = nullptr;

        std::vector<LightsSamplingStrategy> m_lsD, m_lsP;
        TileCtx m_ctx; // immutable during a pass

        sppm::Grid m_grid;
        sppm::Grid m_gridV;               // volume hitpoints
        sppm::Arena m_arena;
        sppm::PassStats m_stats;
        uint32_t m_nValid = 0;          // surface hitpoints this pass
        uint32_t m_nValidV = 0;         // volume hitpoints this pass
        bool m_arenaStale = true;       // force a fresh arena on the first pass
        bool m_radiusSeeded = false;    // R2 seeded by the first non-empty pass
        bool m_radiusSeededV = false;   // R2V seeded by the first volume pass

        // Medium enclosing the camera origin.
        UInt32P m_camMedium = UInt32P(LUX2_MEDIUM_CLEAR);

#ifdef LUX2_SPPM_DEBUG
        // Firefly diagnosis store (null unless params.diag).
        std::unique_ptr<SppmDiagStore> m_diagStore;
#endif

        // Eye pass traversal order.
        std::shared_ptr<PixelSampler> m_eyePixelSampler;

        // Dedicated ld stream for photons, sized to the pass.
        std::unique_ptr<Sampler> m_photonSampler;
    };

} // namespace lux2

#endif // LUX2_INTEGRATORS_SPPM_H
