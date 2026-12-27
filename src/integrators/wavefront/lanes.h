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

// Lane tails for wavefront store walkers.

#ifndef LUX2_INTEGRATORS_WF_LANES_H
#define LUX2_INTEGRATORS_WF_LANES_H

#include "integrators/wavefront/lane/blend.h"
#include "integrators/wavefront/lane/jobs.h"
#include "integrators/wavefront/lane/lane_core.h"

#include "core/math/geometry.h"
#include "core/math/math.h"
#include "core/math/ray.h"
#include "core/math/vecp.h"

#include <enoki/array.h>

namespace lux2
{
    namespace wf
    {
        // Eye subpath lane.
        template <typename Value>
        struct EyeLanesT
        {
            using LaneCore = LaneCoreT<Value>;
            using UInt32P  = enoki::uint32_array_t<Value>;
            using Int32P   = enoki::int32_array_t<Value>;
            using FloatP   = Value;
            using Point3fP = Point<Value, 3>;
            using Normal3fP = Normal<Value, 3>;
            using MaskP    = enoki::mask_t<Value>;

            LaneCore core;
            UInt32P path;   // pool path id
            UInt32P slot;   // sample slot
            Int32P v;       // vertices written
            FloatP alpha;   // film coverage
            FloatP firstT;  // first hit distance
            FloatP prevPdf, prevCosi;
            Point3fP prevP;
            Normal3fP prevN;
            MaskP prevRecvHasN; // Pdf_L hemisphere test at the previous vertex
            // O(1) MIS recursion state.
            FloatP misAns, misB; // Ans,B of the last written vertex
            FloatP misRevPrev;   // pw(pRev) of the vertex before the last one
            MaskP specPrev;      // last vertex' sampled lobe was specular

            static EyeLanesT Fresh(const PixelPlan &plan)
            {
                const RayP &cam = plan.primary;
                EyeLanesT s;
                s.core.o = cam.o;
                s.core.d = cam.d;
                s.core.mint = cam.mint;
                s.core.maxt = cam.maxt;
                s.core.time = cam.time;
                s.core.medium = UInt32P(LUX2_MEDIUM_CLEAR);
                s.core.sw = plan.sw;
                s.core.beta = SWCSpectrumP(1.f);
                s.core.seed = plan.seed;
                s.core.sampleIdx = plan.sampleIdx;
                s.core.alive = plan.fill;
                s.core.cone = RayCone{plan.coneWidth, plan.coneSpread};
                s.path = UInt32P(0u);
                s.slot = plan.sampleIdx;
                s.v = Int32P(0);
                s.alpha = FloatP(0.f);
                s.firstT = FloatP(INF_F);
                s.prevPdf = FloatP(0.f);
                s.prevCosi = FloatP(0.f);
                s.prevP = cam.o;
                s.prevN = Normal3fP(0.f);
                s.prevRecvHasN = MaskP(true);
                s.misAns = FloatP(0.f);
                s.misB = FloatP(0.f);
                s.misRevPrev = FloatP(0.f);
                s.specPrev = MaskP(false);
                return s;
            }
        };

        using EyeLanes = EyeLanesT<FloatP>;

        LUX2_BLEND_T(EyeLanesT, core, path, slot, v, alpha, firstT, prevPdf,
                     prevCosi, prevP, prevN, prevRecvHasN, misAns, misB,
                     misRevPrev, specPrev)

        // Light subpath lane.
        template <typename Value>
        struct LightLanesT
        {
            using LaneCore  = LaneCoreT<Value>;
            using UInt32P   = enoki::uint32_array_t<Value>;
            using Int32P    = enoki::int32_array_t<Value>;
            using FloatP    = Value;
            using Point3fP  = Point<Value, 3>;
            using Normal3fP = Normal<Value, 3>;

            LaneCore core;
            UInt32P path;
            UInt32P sample; // sample slot
            UInt32P lpSlot; // light path index
            UInt32P loBase; // RNG origin dimension base
            Int32P v;       // vertices written
            FloatP prevPdf, prevCosi;
            Point3fP prevP;
            Normal3fP prevN;
            // O(1) MIS recursion state.
            FloatP misAns, misB; // Ans,B of the last written vertex
            FloatP misRevPrev;   // pw(pRev) of the vertex before the last one
            MaskP specPrev;      // last vertex' sampled lobe was specular

            static LightLanesT Fresh()
            {
                LightLanesT s;
                s.core.alive = MaskP(false);
                // Light subpaths filter at finest mip.
                s.core.cone = RayCone{FloatP(0.f), FloatP(0.f)};
                s.path = UInt32P(0u);
                s.sample = UInt32P(0u);
                s.lpSlot = UInt32P(0u);
                s.loBase = UInt32P(0u);
                s.v = Int32P(0);
                s.prevPdf = FloatP(0.f);
                s.prevCosi = FloatP(0.f);
                s.prevP = Point3fP(0.f);
                s.prevN = Normal3fP(0.f);
                s.misAns = FloatP(0.f);
                s.misB = FloatP(0.f);
                s.misRevPrev = FloatP(0.f);
                s.specPrev = MaskP(false);
                return s;
            }
        };

        using LightLanes = LightLanesT<FloatP>;

        LUX2_BLEND_T(LightLanesT, core, path, sample, lpSlot, loBase, v,
                     prevPdf, prevCosi, prevP, prevN, misAns, misB,
                     misRevPrev, specPrev)

    } // namespace wf
} // namespace lux2

// ---------------------------------------------------------------------------
// Enoki struct support.
// ---------------------------------------------------------------------------
ENOKI_STRUCT_SUPPORT(lux2::wf::EyeLanesT, core, path, slot, v, alpha, prevPdf,
                     prevCosi, prevP, prevN, prevRecvHasN, misAns, misB,
                     misRevPrev, specPrev)
ENOKI_STRUCT_SUPPORT(lux2::wf::LightLanesT, core, path, sample, lpSlot, loBase,
                     v, prevPdf, prevCosi, prevP, prevN, misAns, misB,
                     misRevPrev, specPrev)

#endif // LUX2_INTEGRATORS_WF_LANES_H
