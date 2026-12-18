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

// Resolve conditionally null materials.

#ifndef LUX2_INTEGRATORS_LANE_RESOLVE_H
#define LUX2_INTEGRATORS_LANE_RESOLVE_H

#include "core/bsdfptr_table.h"
#include "core/rng.h"

namespace lux2
{
    // Nesting cap for mix -> child -> (mix ->) ... resolution.
    constexpr int MAX_MIX_DEPTH = 8;

    // Salt for the child pick.
    constexpr uint64_t MIXPICK_SALT_BASE = 0x4D49585049434Bull;

    // Walk matID through resolving materials until a nonresolvable one.
    inline UInt32P ResolveMatID(const BsdfPtrTable &table, UInt32P matID,
                                const DifferentialGeometryP &dg,
                                const SpectrumWavelengthsP &sw, RNGP &rng,
                                MaskP active)
    {
        MaskP pending = active;
        for (int lvl = 0; lvl < MAX_MIX_DEPTH && any(pending); ++lvl)
        {
            const BSDFPtr b = table.Gather(matID, pending);
            pending = pending && b->MayResolve(pending);
            if (none(pending))
                break;
            const FloatP u = rng.NextFloat(pending);
            matID = select(pending, b->PickChildID(dg, sw, u, pending), matID);
        }
        return matID;
    }

} // namespace lux2

#endif // LUX2_INTEGRATORS_LANE_RESOLVE_H
