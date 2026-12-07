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

#ifndef LUX2_BSDF_UTIL_H
#define LUX2_BSDF_UTIL_H

#include "core/bsdf.h"
#include "core/fresnel.h"
#include "core/math/math.h"

namespace lux2
{

    // BSDF ng side test where Dot(wi, ng) / Dot(wo, ng) and zeroed when
    // |Dot(wo, ng)| is grazing so the lane can be rejected.
    inline FloatP sideTest(const Vector3fP &wo, const Vector3fP &wi,
                           const DifferentialGeometryP &dg)
    {
        const FloatP cosWo = dot(wo, dg.ng);
        // Legacy MultiBSDF/SingleBSDF sideTest rejects with MachineEpsilon::E(1.f).
        return select(abs(cosWo) < EPS_ONE, FloatP(0.f),
                      dot(wi, dg.ng) / cosWo);
    }

    // The eye path (Radiance == reverse=true) must not apply the ng Jacobian
    // because this would double count the shading normal correction.
    inline FloatP modeJacobian(TransportMode mode, const FloatP &st)
    {
        // Mode is scalar, so a plain branch is ok.
        return mode == TransportMode::Importance ? abs(st) : FloatP(1.f);
    }

    // Thin film interference multiplier on a specular reflection where
    // f *= cos^2(4*pi*film/lambda * sqrt(filmindex^2 - sin^2 theta) + pi).
    inline FloatP filmPhase(const FloatP &film, const FloatP &filmindex,
                            const FloatP &sinTheta2, const FloatP &lambdaNm)
    {
        const FloatP s =
            sqrt(max(filmindex * filmindex - sinTheta2, FloatP(0.f)));
        const FloatP pd =
            fmadd(FloatP(4.f) * PI * film / lambdaNm, s, FloatP(PI));
        const FloatP c = cos(pd);
        return c * c;
    }

    // Cauchy dispersion IOR eta(lambda) = index + cb / lambda^2.
    inline FloatP cauchyIor(const FloatP &index, const FloatP &cb,
                            const FloatP &lambdaNm)
    {
        return index + cb / (lambdaNm * lambdaNm);
    }

    // Legacy FresnelCauchy dielectric reflectance at signed cosi (>0 entering,
    // <0 exiting) with the Cauchy IOR.
    inline FloatP cauchyFresnel(const FloatP &ior, const FloatP &cosi)
    {
        FresnelGeneralP fg;
        fg.eta = ior;
        fg.k = FloatP(0.f);
        fg.model = FresnelModel::Dielectric;
        return FresnelGeneralEvaluate(fg, cosi);
    }

} // namespace lux2

#endif // LUX2_BSDF_UTIL_H
