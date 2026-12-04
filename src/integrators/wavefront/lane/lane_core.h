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

// Lane state for all integrators.

#ifndef LUX2_INTEGRATORS_LANE_LANE_CORE_H
#define LUX2_INTEGRATORS_LANE_LANE_CORE_H

#include "integrators/wavefront/lane/blend.h"
#include "integrators/wavefront/lane/jobs.h"

#include "core/color/color.h"
#include "core/math/geometry.h"
#include "core/math/ray.h"
#include "core/math/vecp.h"

#include <enoki/array.h>

namespace lux2
{
    // Isotropic ray cone.
    template <typename Value>
    struct RayConeT
    {
        using FloatP = Value;

        FloatP width;
        FloatP spread;

        ENOKI_STRUCT(RayConeT, width, spread)
    };

    using RayCone = RayConeT<FloatP>;

    LUX2_BLEND_T(RayConeT, width, spread)

    // Select.
    inline RayCone Select(const MaskP &m, const RayCone &a, const RayCone &b)
    {
        return RayCone{enoki::select(m, a.width, b.width),
                       enoki::select(m, a.spread, b.spread)};
    }

    // Cone for the ray spawned from an arrived cone at a bounce.
    inline RayCone NextCone(const RayCone &arrived, const MaskP &specular)
    {
        return RayCone{select(specular, arrived.width, FloatP(0.f)),
                       select(specular, arrived.spread, FloatP(0.f))};
    }

    // The segment being traced and the sample identity for random streams.
    template <typename Value>
    struct LaneCoreT
    {
        using FloatP           = Value;
        using UInt32P          = enoki::uint32_array_t<Value>;
        using MaskP            = enoki::mask_t<Value>;
        using Point3fP         = Point<Value, 3>;
        using Vector3fP        = Vector<Value, 3>;
        using SWCSpectrumP     = Value;
        using SpectrumWavelengthsP = SpectrumWavelengths<Value>;
        using RayCone          = RayConeT<Value>;

        Point3fP o;
        Vector3fP d;
        FloatP mint, maxt;
        FloatP time; // for motion blur
        UInt32P medium;
        SpectrumWavelengthsP sw;
        SWCSpectrumP beta; // accumulated throughput
        UInt32P seed, sampleIdx;
        MaskP alive;
        RayCone cone; // texture filter footprint carrier

        ENOKI_STRUCT(LaneCoreT, o, d, mint, maxt, time, medium, sw, beta, seed,
                     sampleIdx, alive, cone)
    };

    using LaneCore = LaneCoreT<FloatP>;

    LUX2_BLEND_T(LaneCoreT, o, d, mint, maxt, time, medium, sw, beta, seed,
                 sampleIdx, alive, cone)

    // Rebuild the Embree boundary ray.
    inline RayP MakeRay(const LaneCore &c)
    {
        RayP r;
        r.o = c.o;
        r.d = c.d;
        r.mint = c.mint;
        r.maxt = c.maxt;
        r.time = c.time;
        r.medium = c.medium;
        r.wavelengths = c.sw.w;
        r.mask = UInt32P(0xFFFFFFFFu);
        r.alive = c.alive;
        return r;
    }

    // Refill dead lanes with blend. CursorT is JobCursor or
    // PixelSamplerCursor.
    template <class Lane, class SamplerT, class CursorT>
    void RefillLanes(Lane &lane, const Camera *camera, const SamplerT &sampler,
                     CursorT &jobs, uint64_t sampleBasis, int k = 2)
    {
        PixelPlan plan;
        if (!PlanPixels(camera, sampler, jobs, sampleBasis, lane.core.alive, k,
                        plan))
            return;
        lane = Blend(plan.fill, Lane::Fresh(plan), lane);
    }

} // namespace lux2

// ---------------------------------------------------------------------------
// Enoki struct support.
// ---------------------------------------------------------------------------
ENOKI_STRUCT_SUPPORT(lux2::RayConeT, width, spread)
ENOKI_STRUCT_SUPPORT(lux2::LaneCoreT, o, d, mint, maxt, time, medium, sw, beta,
                     seed, sampleIdx, alive, cone)

#endif // LUX2_INTEGRATORS_LANE_LANE_CORE_H
