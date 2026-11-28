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

// Shared SPPM data structures: hitpoint record layout, grid record layout
// and parameters.

#ifndef LUX2_INTEGRATORS_SPPM_TYPES_H
#define LUX2_INTEGRATORS_SPPM_TYPES_H

#include "core/memory/huge_alloc.h"
#include "core/spatial/hash_grid.h"
#include "integrators/wavefront/storage.h"

#include <cstdint>
#include <string>

namespace lux2
{
    namespace wf
    {
        // Hitpoint aux record (32 words, crop-pixel indexed, NOT in the
        // grid). Written once per pass by the eye walker, read by the
        // photon walker only for lanes that passed the grid distance test,
        // via wf::LoadField<HpTag::x>(base, pixelId, mask).
        //
        // 28 field words + 1 pair word = 29 <= 32.
#define SPPM_HP_FIELDS(X)                                          \
    X(V3, p)                                                       \
    X(V3, n) X(V3, ng) X(V3, wo) X(V3, dp_du) X(V3, dp_dv)        \
        X(V3, dp_ds) X(V3, dp_dt) X(V2, uv) X(F, beta) X(F, spare)
        // matID in the low half, flags in the high half (bit0 = entering).
#define SPPM_HP_PAIRS(X) X(matID, flags)

        LUX2_RECORD(Hp, SPPM_HP_FIELDS, SPPM_HP_PAIRS, 32)
        constexpr uint32_t HP_WORDS = 32;
    } // namespace wf

    namespace sppm
    {
        // Grid record, 8 words / 32 B. Word order is dictated by HashGrid:
        // xyz must be words 0..2, the radius word is passed to BuildSpheres.
        using Grid = HashGrid<8>;
        constexpr uint32_t GW_P = 0;  // 0,1,2
        constexpr uint32_t GW_R = 3;  // current search radius (QueryAt
                                      // tests d2 <= r*r on this word)
        constexpr uint32_t GW_ID = 4; // crop pixel index (aux + stats key)
        constexpr uint32_t GW_NG = 5; // 5,6,7 geometric normal (plane test)
        constexpr uint32_t INVALID_HP = 0xFFFFFFFFu;

        struct Params
        {
            uint32_t photonsPerPass = 1000000;
            int maxEyeDepth = 16;
            int maxPhotonDepth = 16;
            double alpha = 0.7;          // radius reduction
            float startRadiusScale = 2.f;
            bool includeEnvironment = true;
            bool directLightSampling = true;
            bool storeGlossy = false;
            // Legacy default: pass-driven shrink R2 *= (p+alpha)/(p+1).
            bool useProba = true;
            // Reject photons whose plane distance to the hitpoint exceeds
            // planeTol * R (0 = off). Cuts thin-wall light leaks.
            float planeTol = 0.f;
            uint32_t wavelengthStrata = 8; // 0 = fresh random wavelength per pass
            std::string lightStrategy = "one";
            std::string lightPathStrategy = "one";
            // Legacy SPPM-owned pixel sampler: orders the eye-pass job
            // queue (hilbert/linear/lowdiscrepancy). Locality only.
            std::string pixelSampler = "hilbert";
        };

        struct PassStats
        {
            double photonsEmitted = 0.0; // running Ne over all passes
            uint32_t pass = 0;
        };

    } // namespace sppm
} // namespace lux2

#endif // LUX2_INTEGRATORS_SPPM_TYPES_H
