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

#ifndef LUX2_TEXTURES_NOISE_BUMP_H
#define LUX2_TEXTURES_NOISE_BUMP_H

#include "core/bsdf.h"
#include "core/math/math.h"

#include <enoki/array.h>

namespace lux2
{
    // Generic finite difference height gradient for procedural textures.
    template <typename EvalFn>
    inline void GenericBumpDuv(const EvalFn &eval, const DifferentialGeometryP &dg,
                               FloatP *du, FloatP *dv)
    {
        const FloatP base = eval(dg);

        // A zero footprint still yields a finite difference.
        const FloatP delta = select(dg.footprint > FloatP(1e-6f), dg.footprint,
                                    FloatP(1e-4f));

        // Offset along dp_du by `delta` world units.
        const FloatP duLen = enoki::sqrt(dot(dg.dp_du, dg.dp_du));
        const FloatP uu = delta / max(duLen, FloatP(EPS_DENOM));
        DifferentialGeometryP dgu = dg;
        dgu.p = dg.p + uu * dg.dp_du;
        *du = (eval(dgu) - base) / uu;

        // Offset along dp_dv by `delta` world units.
        const FloatP dvLen = enoki::sqrt(dot(dg.dp_dv, dg.dp_dv));
        const FloatP vv = delta / max(dvLen, FloatP(EPS_DENOM));
        DifferentialGeometryP dgv = dg;
        dgv.p = dg.p + vv * dg.dp_dv;
        *dv = (eval(dgv) - base) / vv;
    }

} // namespace lux2

#endif // LUX2_TEXTURES_NOISE_BUMP_H
