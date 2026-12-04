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

#include "core/memory/huge_alloc.h"
#include "core/spatial/hash_grid.h"
#include "integrators/wavefront/storage.h"

#include <cstdint>
#include <string>

#include <x86intrin.h>

namespace lux2
{
    namespace wf
    {
        // Hitpoint aux record.
#define SPPM_HP_FIELDS(X)               \
    X(V3, p)                            \
    X(V3, n)                            \
    X(V3, ng)                           \
    X(V3, wo) X(V3, dp_du) X(V3, dp_dv) \
        X(V3, dp_ds) X(V3, dp_dt) X(V2, uv) X(F, beta) X(F, spare)
        // matID in the low half, flags in the high half (bit0 = entering).
#define SPPM_HP_PAIRS(X) X(matID, flags)

        LUX2_RECORD(Hp, SPPM_HP_FIELDS, SPPM_HP_PAIRS, 32)
        constexpr uint32_t HP_WORDS = 32;
    } // namespace wf

    namespace sppm
    {
        // Grid record, 8 words/32B.
        using Grid = HashGrid<8>;
        constexpr uint32_t GW_P = 0;  // 0,1,2
        constexpr uint32_t GW_R = 3;  // current search radius
        constexpr uint32_t GW_ID = 4; // crop pixel index
        constexpr uint32_t GW_NG = 5; // 5,6,7 geometric normal
        constexpr uint32_t INVALID_HP = 0xFFFFFFFFu;

        // Bit 31 of the GW_ID word marks a VOLUME hitpoint.
        constexpr uint32_t HP_VOLUME_BIT = 0x80000000u;

        // Photon accumulator.
        struct DepRec
        {
            float x, y, z;
            uint32_t c;
        };
        static_assert(sizeof(DepRec) == 16,
                      "deposit record must be 16 B (one cache line/4)");

        // Locked add of (x, y, z, 1) into a DepRec via cmpxchg16b. Every
        // concurrent update of a DepRec must go through this path.
        inline void AddDeposit(DepRec &d, float x, float y, float z)
        {
            const __m128 add = _mm_setr_ps(x, y, z, 0.f);
            const __m128i one = _mm_setr_epi32(0, 0, 0, 1);
            __int128 *p = reinterpret_cast<__int128 *>(&d);
            __m128i old = _mm_load_si128(reinterpret_cast<const __m128i *>(p));
            for (;;)
            {
                const __m128i sum = _mm_castps_si128(
                    _mm_add_ps(_mm_castsi128_ps(old), add));
                const __m128i next =
                    _mm_add_epi32(_mm_blend_epi32(sum, old, 0x8), one);
                const __int128 seen = __sync_val_compare_and_swap(
                    p, (__int128)old, (__int128)next);
                if (seen == (__int128)old)
                    return;
                old = (__m128i)seen; // lost the race: retry on the new value
            }
        }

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
            // Lux radius shrink R2 *= (p+alpha)/(p+1).
            bool useProba = true;
            // Reject photons whose plane distance to the hitpoint exceeds
            // planeTol * R (0 = off). Cuts thin-wall light leaks.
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
