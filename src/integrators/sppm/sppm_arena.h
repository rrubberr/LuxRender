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

// Persistent storage for the SPPM integrator.

#ifndef LUX2_INTEGRATORS_SPPM_ARENA_H
#define LUX2_INTEGRATORS_SPPM_ARENA_H

#include "integrators/sppm/sppm_basic.h"
#include "integrators/sppm/sppm_hitset.h"
#include "integrators/sppm/sppm_logs.h"
#include "integrators/sppm/sppm_types.h"

#include "core/memory/par_buffer.h"
#include "core/memory/record_pool.h"
#include "core/parallel/parallel_util.h"
#include "core/spatial/point_grid.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace lux2
{
    namespace sppm
    {
        // What one worker keeps between regions of a pass.
        struct WorkerState
        {
            // Append cursors of eye hitpoints, photon vertices.
            RecordLog eyeS, eyeV, phS, phV;
            // Running bboxes of what was appended (in registers).
            VBox eyeBoxS, eyeBoxV, phBoxS, phBoxV;
            // Reduced at the end of a region.
            Box rEyeS, rEyeV, rPhS, rPhV;
            // Max of the radius^2 in the update sweep.
            float maxR2S = 0.f, maxR2V = 0.f;
            uint64_t deposited = 0;
        };

        struct Arena
        {
            uint32_t w = 0, h = 0;
            size_t pixels = 0;

            ParBuffer<PixelState> px;
            ParBuffer<float> indirect; // 3 floats per pixel
            ParBuffer<uint32_t> slotS; // pixel -> slot, INVALID_HP if none
            ParBuffer<uint32_t> slotV;

            HitSet hitS, hitV;
            PointGrid gridS, gridV;
            RecordPool eyeS, eyeV; // hitpoints; side word = pixel
            RecordPool phS, phV;   // photon vertices

            uint32_t nWorkers = 0;
            std::unique_ptr<Padded<WorkerState>[]> workers;

            // Radius^2 upper bound over all pixels sets the photon grid cell size.
            float boundR2S = 0.f, boundR2V = 0.f;

            // (Re)allocate for a w x h crop and a photon round of `roundPhotons`.
            void Init(uint32_t W, uint32_t H, const Params &p,
                      uint32_t roundPhotons, bool hasMedia)
            {
                w = W;
                h = H;
                pixels = size_t(W) * size_t(H);
                px.ReserveExact(pixels);
                indirect.ReserveExact(pixels * 3u);
                slotS.ReserveExact(pixels);
                slotV.ReserveExact(pixels);
                PixelState *pp = px.data();
                float *ind = indirect.data();
                uint32_t *sS = slotS.data(), *sV = slotV.data();
                ParallelChunks(pixels, 1u << 14,
                               [&](uint32_t, uint64_t b, uint64_t e)
                               {
                                   for (uint64_t i = b; i != e; ++i)
                                   {
                                       pp[i] = PixelState{};
                                       ind[i * 3 + 0] = ind[i * 3 + 1] =
                                           ind[i * 3 + 2] = 0.f;
                                       sS[i] = INVALID_HP;
                                       sV[i] = INVALID_HP;
                                   }
                               });

                nWorkers = WorkerCount();
                workers.reset(new Padded<WorkerState>[nWorkers]);

                // One open segment per worker is partly wasted.
                const uint32_t slack = 2u * nWorkers + 4u;
                eyeS.Init(wf::HP_WORDS, pixels, slack, 1);
                eyeV.Init(wf::HV_WORDS, pixels, slack, 1);

                const uint64_t dS = uint64_t(std::max(0, p.maxPhotonDepth)) + 1u;
                phS.Init(wf::PHV_WORDS, uint64_t(roundPhotons) * dS, slack);
                if (p.storeVolume && hasMedia)
                {
                    const uint64_t dV =
                        uint64_t(std::max(0, p.maxPhotonVolumeDepth >= 0
                                                 ? p.maxPhotonVolumeDepth
                                                 : p.maxPhotonDepth)) +
                        1u;
                    phV.Init(wf::PHV_WORDS, uint64_t(roundPhotons) * dV, slack);
                }
                boundR2S = boundR2V = 0.f;
            }

            void ResetEyePools()
            {
                eyeS.Reset();
                eyeV.Reset();
            }
            void ResetPhotonPools()
            {
                phS.Reset();
                phV.Reset();
            }
        };

    } // namespace sppm
} // namespace lux2

#endif // LUX2_INTEGRATORS_SPPM_ARENA_H
