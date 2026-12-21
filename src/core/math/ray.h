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

#ifndef LUX2_RAY_H
#define LUX2_RAY_H

#include "core/math/vecp.h"
#include "core/math/geometry.h"
#include "core/color/spectrum.h"

#include <limits>

namespace lux2
{

    // Medium registry ids. 0 is the ambient medium.
    constexpr std::uint32_t LUX2_MEDIUM_CLEAR = 0u;

    // All IDs are unsigned!
    constexpr std::uint32_t LUX_NO_LIGHT = 0xFFFFFFFFu;

    // ---------------------------------------------------------------------------
    // RayP
    // ---------------------------------------------------------------------------

    template <typename Value>
    struct Ray
    {
        using FloatP = Value;
        using UInt32P = enoki::uint32_array_t<Value>;
        using MaskP = enoki::mask_t<Value>;
        using Point3fP = Point<Value, 3>;
        using Vector3fP = Vector<Value, 3>;

        Point3fP o;         // ray origin (3*FloatP)
        Vector3fP d;        // ray direction (3*FloatP)
        FloatP mint;        // minimum distance on the ray segment
        FloatP maxt;        // maximum distance on the ray segment
        FloatP time;        // motion blur time
        FloatP wavelengths; // SWA wavelengths

        // Index into the Scene medium registry.
        UInt32P medium = UInt32P(LUX2_MEDIUM_CLEAR);

        // Visibility-group bitmask. Default to all.
        UInt32P mask = UInt32P(0xFFFFFFFFu);

        // Lane activity.
        MaskP alive = MaskP(true);

        ENOKI_STRUCT(Ray, o, d, mint, maxt, time, wavelengths, medium, mask,
                     alive)

        // Construct a ray packet from origin/direction.
        Ray(const Point3fP &o, const Vector3fP &d,
            const FloatP &mint, const FloatP &maxt, const FloatP &time)
            : o(o), d(d), mint(mint), maxt(maxt), time(time) {}

        // Position along the ray at parameter t: o + d * t.
        Point3fP operator()(const FloatP &t) const { return fmadd(d, t, o); }

        // Initialize batch fields for a primary ray batch.
        void InitPayload()
        {
            alive = MaskP(true);
            mask = UInt32P(0xFFFFFFFFu);
            medium = UInt32P(LUX2_MEDIUM_CLEAR);
        }
    };
    
    using RayP = Ray<FloatP>;

    // The result of tracing a RayP packet against the Embree scene.
    template <typename Value>
    struct Hit
    {
        using UInt32P = enoki::uint32_array_t<Value>;
        using FloatP = Value;
        using MaskP = enoki::mask_t<Value>;
        using Point3fP = Point<Value, 3>;
        using Normal3fP = Normal<Value, 3>;
        using Point2fP = Point<Value, 2>;
        using Vector3fP = Vector<Value, 3>;

        UInt32P geomID; // mesh/geometry index
        UInt32P primID; // triangle index within the geometry
        FloatP t;       // hit distance along the ray
        FloatP b1, b2;  // barycentrics; b0 = 1 - b1 - b2
        MaskP hit;      // active && tfar changed

        // Derived by ShadeHit().
        Point3fP p;      // interpolated position
        Normal3fP ngeo;  // face forward geometric normal
        Normal3fP sh_n;  // normalized interpolated vertex normal
        Point2fP uv;     // interpolated texture coords
        UInt32P matID;   // per-triangle material index
        UInt32P lightID; // per-triangle area-light index, or LUX_NO_LIGHT

        // Triangle medium binding. Front is +ngeo, back is -ngeo.
        UInt32P mediumFrontID = UInt32P(LUX2_MEDIUM_CLEAR);
        UInt32P mediumBackID = UInt32P(LUX2_MEDIUM_CLEAR);

        // Shading frame from the UV gradient (Legacy dpdu/dpdv and sn/tn).
        Vector3fP dp_du;
        Vector3fP dp_dv;
        Vector3fP dp_ds;
        Vector3fP dp_dt;

        ENOKI_STRUCT(Hit, geomID, primID, t, b1, b2, hit, p, ngeo, sh_n, uv,
                     matID, lightID, mediumFrontID, mediumBackID, dp_du, dp_dv,
                     dp_ds, dp_dt)
    };

    using HitP = Hit<FloatP>;

} // namespace lux2

// ---------------------------------------------------------------------------
// Enoki struct support.
// ---------------------------------------------------------------------------
ENOKI_STRUCT_SUPPORT(lux2::Ray, o, d, mint, maxt, time, wavelengths, medium,
                     mask, alive)
ENOKI_STRUCT_SUPPORT(lux2::Hit, geomID, primID, t, b1, b2, hit, p, ngeo, sh_n,
                     uv, matID, lightID, mediumFrontID, mediumBackID, dp_du,
                     dp_dv, dp_ds, dp_dt)

#endif // LUX2_RAY_H
