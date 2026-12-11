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

// Shared wavefront types.

#ifndef LUX2_INTEGRATORS_WF_TYPES_H
#define LUX2_INTEGRATORS_WF_TYPES_H

#include "integrators/debug/integrator_debug.h"
#include "integrators/wavefront/lane/tile_ctx.h"

#include <cstdint>

namespace lux2
{
    // Diagnostic configuration.
    struct DiagConfig
    {
        bool noMis = false;    // w = 1 (isolates each strategy's Lc)
        float misPower = 2.f;  // exponent p in the power heuristic (0,1,2)
        bool diag = false;     // enable DiagStore tallies and firefly recorder
        float threshold = 0.f; // firefly record threshold (0 = off)
    };

    // Bidirectional's estimator state and debug accumulator.
    struct WalkCtx : TileCtx
    {
        const Camera *camera = nullptr;
        int eyeDepth = 8, lightDepth = 8;
        // Total-vertex cap for the O(1) MIS recursion, so a connection (t,s) is
        // emitted only when s + t <= vMax.
        int vMax = 9;
        FloatP eyeRR, lightRR; // eyeThreshold, lightThreshold
        UInt32P cameraMediumID = UInt32P(LUX2_MEDIUM_CLEAR);
        // Verify that uniform area conversions of a solid angle
        // pdf recover the selection pdf.
        bool checkDensity = false;
        // Diagnostic accumulator.
        BidirDiagLocal *diag = nullptr;
        DiagConfig cfg;
    };

} // namespace lux2

#endif // LUX2_INTEGRATORS_WF_TYPES_H
