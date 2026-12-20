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

#ifndef LUX2_INTEGRATORS_SPPM_TYPES_H
#define LUX2_INTEGRATORS_SPPM_TYPES_H

#include "integrators/sppm/sppm_basic.h"
#include "integrators/wavefront/storage.h"

#include <cstdint>
#include <string>

namespace lux2
{
    namespace wf
    {
        // Hitpoint record, 128 B.
#define SPPM_HP_FIELDS(X)               \
    X(V3, p)                            \
    X(V3, n)                            \
    X(V3, ng)                           \
    X(V3, wo) X(V3, dp_du) X(V3, dp_dv) \
        X(V3, dp_ds) X(V3, dp_dt) X(V2, uv) X(F, beta) X(U, xformSlot)
        // matID in the low half, flags in the high half (bit0 = entering).
#define SPPM_HP_PAIRS(X) X(matID, flags)

        LUX2_RECORD(Hp, SPPM_HP_FIELDS, SPPM_HP_PAIRS, 32)
        constexpr uint32_t HP_WORDS = 32;

        // Compact volume hitpoint record, 32 B.
#define SPPM_HV_FIELDS(X) X(V3, p) X(V3, wo) X(F, betaOverSigmaS) X(U, med)
        LUX2_RECORD(Hv, SPPM_HV_FIELDS, LUX2_NO_PAIRS, 8)
        constexpr uint32_t HV_WORDS = 8;

        // Photon vertex, 32 B. `pad` carries the photon index.
#define SPPM_PHV_FIELDS(X) X(V3, p) X(V3, wi) X(F, phi) X(U, pad)
        LUX2_RECORD(PhVtx, SPPM_PHV_FIELDS, LUX2_NO_PAIRS, 8)
        constexpr uint32_t PHV_WORDS = 8;
    } // namespace wf

    namespace sppm
    {
        struct Params
        {
            uint32_t photonsPerPass = 1000000;
            int maxEyeDepth = 16;
            int maxPhotonDepth = 16;
            double alpha = 0.7; // radius reduction
            float startRadiusScale = 2.f;
            bool includeEnvironment = true;
            bool directLightSampling = true;
            bool storeGlossy = false;
            // Legacy radius shrink R2 *= (p+alpha)/(p+1).
            bool useProba = true;
            // Reject photons whose plane distance to the hitpoint exceeds
            // planeTol * R (0 = off). Cuts light leaks.
            float planeTol = 0.f;
            uint32_t wavelengthStrata = 8; // 0 = random wavelength per pass
            std::string lightStrategy = "one";
            std::string lightPathStrategy = "one";
            // Orders the eye-pass job queue (hilbert/linear/lowdiscrepancy).
            std::string pixelSampler = "hilbert";

            // Participating media.
            bool storeVolume = true;
            // 0 = derive the initial volume radius from the hitpoint spread.
            float startRadiusVolume = 0.f;
            // -1 = share maxPhotonDepth for volume photon vertices.
            int maxPhotonVolumeDepth = -1;

            // Record contributions above diagthreshold
            // (0 = off). Requires LUX2_SPPM_DEBUG build.
            bool diag = false;
            float diagThreshold = 0.f;
        };

        struct PassStats
        {
            double photonsEmitted = 0.0; // running Ne over all passes
            uint32_t pass = 0;
        };

    } // namespace sppm
} // namespace lux2

#endif // LUX2_INTEGRATORS_SPPM_TYPES_H
