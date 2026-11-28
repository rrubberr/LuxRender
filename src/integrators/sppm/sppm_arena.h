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

// All persistent, huge-page backed SPPM storage. Allocated once to the
// film's crop pixel count (and a fixed photon-log capacity) in Start(),
// then reused every pass: no per-pass allocation or page-fault storm.

#ifndef LUX2_INTEGRATORS_SPPM_ARENA_H
#define LUX2_INTEGRATORS_SPPM_ARENA_H

#include "core/memory/huge_alloc.h"

#include <cstdint>

namespace lux2
{
    namespace sppm
    {
        struct Arena
        {
            uint32_t w = 0, h = 0, pixels = 0;

            // Eye-pass, pixel-indexed.
            HugeVector<uint32_t> aux;      // pixels * HP_WORDS
            HugeVector<uint32_t> gridByPx; // pixels * 8, GW_ID=INVALID if none

            // Compacted grid records + progressive statistics.
            HugeVector<uint32_t> gridRecs; // <= pixels * 8
            HugeVector<float> R2;          // current radius^2 (legacy r^2)
            HugeVector<double> N;          // cumulative photon count
            HugeVector<float> tauX, tauY, tauZ;
            HugeVector<uint8_t> seen;

            // Per-pass photon accumulators, filled by atomic deposit in the
            // photon pass and drained by UpdatePhase. phi is XYZ (3/pixel);
            // cnt counts (photon,hitpoint) contributions.
            HugeVector<float> phi; // pixels * 3
            HugeVector<uint32_t> cnt;

            // Resolve staging: 3 floats per pixel, handed to
            // Film::SetIndirectXYZ.
            HugeVector<float> indirect;

            void Init(uint32_t W, uint32_t H)
            {
                w = W;
                h = H;
                pixels = W * H;
                const size_t n = pixels;
                aux.assign(n * 32, 0u);
                gridByPx.assign(n * 8, 0u);
                gridRecs.assign(n * 8, 0u);
                R2.assign(n, 0.f);
                N.assign(n, 0.0);
                tauX.assign(n, 0.f);
                tauY.assign(n, 0.f);
                tauZ.assign(n, 0.f);
                seen.assign(n, 0);
                phi.assign(n * 3, 0.f);
                cnt.assign(n, 0u);
                indirect.assign(n * 3, 0.f);
            }
        };

    } // namespace sppm
} // namespace lux2

#endif // LUX2_INTEGRATORS_SPPM_ARENA_H
