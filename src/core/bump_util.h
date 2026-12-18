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

#ifndef LUX2_BUMP_UTIL_H
#define LUX2_BUMP_UTIL_H

#include "core/bsdf.h"
#include "core/math/math.h"
#include "core/texture.h"

#include <enoki/array.h>

namespace lux2
{
    // Legacy Material::Bump perturbs the shading normal dg->n by the height
    // gradient recovered from a bump texture, masked by active.
    inline void applyBump(const FloatTexture *bump, DifferentialGeometryP *dg,
                          MaskP active)
    {
        if (!bump || none(active))
            return;

        FloatP du, dv;
        bump->GetDuv(*dg, &du, &dv);

        // dpdu += du * nn ; dpdv += dv * nn (legacy offsets both by nn).
        const Vector3fP nn(dg->n.x(), dg->n.y(), dg->n.z());
        const Vector3fP dpdu = dg->dp_du + du * nn;
        const Vector3fP dpdv = dg->dp_dv + dv * nn;

        Normal3fP nb(enoki::cross(dpdu, dpdv));
        const FloatP l2 = dot(nb, nb);
        // Normalize with a degenerate fallback to the original normal.
        nb = select(l2 > EPS_DENOM,
                    Normal3fP(nb * rsqrt(max(l2, EPS_DENOM))), dg->n);
        // Keep in the original hemisphere (legacy indirect-UVN reversal).
        nb = select(dot(dg->n, nb) < FloatP(0.f), -nb, nb);

        enoki::masked(dg->n, active) = nb;
    }

} // namespace lux2

#endif // LUX2_BUMP_UTIL_H
