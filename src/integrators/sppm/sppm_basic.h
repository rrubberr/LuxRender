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

// Dependency free SPPM records.

#ifndef LUX2_INTEGRATORS_SPPM_BASIC_H
#define LUX2_INTEGRATORS_SPPM_BASIC_H

#include <cstdint>

namespace lux2
{
    namespace sppm
    {
        constexpr uint32_t INVALID_HP = 0xFFFFFFFFu;

        // Hitpoint photon sum for one pass of XYZ and the number of contributing photons.
        struct DepRec
        {
            float x, y, z;
            uint32_t c;
        };
        static_assert(sizeof(DepRec) == 16, "deposit record must be 16 B");

        // Surface and volume hitpoints use the same machinery with a
        // different record layout and eval policy.
        enum Kind : uint32_t
        {
            KIND_SURFACE = 0,
            KIND_VOLUME = 1,
            KIND_COUNT = 2
        };

        // Everything that persists per pixel in one cache line.
        struct alignas(64) PixelState
        {
            float R2;      // surface radius^2
            float tau[3];  // surface flux (XYZ)
            double N;      // surface cumulative photon count
            float R2V;     // volume radius^2
            float tauV[3]; // volume flux (XYZ)
            double NV;     // volume cumulative photon count
            uint8_t seen;  // ever had a surface hitpoint
            uint8_t seenV; // ever had a volume hitpoint
            uint8_t pad[14];
        };
        static_assert(sizeof(PixelState) == 64, "one line per pixel");

    } // namespace sppm
} // namespace lux2

#endif // LUX2_INTEGRATORS_SPPM_BASIC_H
