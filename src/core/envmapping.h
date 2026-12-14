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

#ifndef LUX2_ENVMAPPING_H
#define LUX2_ENVMAPPING_H

#include "core/math/math.h"
#include "core/math/vecp.h"

#include <enoki/array.h>

namespace lux2
{
    // Equirectangular (latlong) environment mapping.
    inline void ToLatLong(const Vector3fP &w, FloatP *s, FloatP *t,
                          FloatP *pdf = nullptr)
    {
        const FloatP cosTheta = clamp(w.z(), FloatP(-1.f), FloatP(1.f));
        const FloatP theta = enoki::acos(cosTheta);
        // phi in (-pi, pi]; wrap to [0, 1).
        FloatP phi = enoki::atan2(w.y(), w.x()) * FloatP(INV_TWOPI);
        phi = phi - enoki::floor(phi);

        enoki::masked(*s, MaskP(true)) = phi;
        enoki::masked(*t, MaskP(true)) = theta * FloatP(INVPI);

        if (pdf)
        {
            const FloatP sinTheta = enoki::sin(theta);
            enoki::masked(*pdf, MaskP(true)) =
                select(sinTheta > FloatP(EPS_DENOM),
                       FloatP(INV_TWOPI * INVPI) /
                           max(sinTheta, FloatP(EPS_DENOM)),
                       FloatP(0.f));
        }
    }

    // uv -> world space direction.
    inline Vector3fP FromLatLong(const FloatP &s, const FloatP &t,
                                 FloatP *pdf = nullptr)
    {
        const FloatP phi = s * FloatP(2.f * PI);
        const FloatP theta = t * FloatP(PI);
        const FloatP sinTheta = enoki::sin(theta);
        const Vector3fP w(sinTheta * enoki::cos(phi),
                          sinTheta * enoki::sin(phi), enoki::cos(theta));
        if (pdf)
        {
            enoki::masked(*pdf, MaskP(true)) =
                select(sinTheta > FloatP(EPS_DENOM),
                       FloatP(INV_TWOPI * INVPI) /
                           max(sinTheta, FloatP(EPS_DENOM)),
                       FloatP(0.f));
        }
        return w;
    }

} // namespace lux2

#endif // LUX2_ENVMAPPING_H
