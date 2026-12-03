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

#ifndef LUX2_ORENNAYAR_UTIL_H
#define LUX2_ORENNAYAR_UTIL_H

#include "core/math/math.h"
#include "core/math/vecp.h"

namespace lux2
{

    // Lambertian/Oren-Nayar diffuse.
    struct OrenNayarCoeffs
    {
        FloatP A, B;
    };

    // Sigma in degrees clamped to [0,90].
    inline OrenNayarCoeffs orenNayarCoeffs(const FloatP &sigmaDeg)
    {
        const FloatP sig = clamp(sigmaDeg, FloatP(0.f), FloatP(90.f));
        const FloatP s = sig * (PI / FloatP(180.f));
        const FloatP sigma2 = s * s;
        return {FloatP(1.f) - sigma2 / (FloatP(2.f) * (sigma2 + FloatP(0.33f))),
                FloatP(0.45f) * sigma2 / (sigma2 + FloatP(0.09f))};
    }

    // The Oren-Nayar multiplier:
    //   A + B * maxcos * sinA * sinB / max(|cosA|, |cosB|)
    // where maxcos = cos(phi_a - phi_b) is the cosine of the angle between the
    // tangent-plane projections of a and b, forced to 0 when either sine is
    // below 1e-4.
    inline FloatP orenNayarTerm(const OrenNayarCoeffs &c, const Vector3fP &a,
                                const Vector3fP &b, const Normal3fP &n)
    {
        const FloatP cosA = dot(a, n);
        const FloatP cosB = dot(b, n);
        const FloatP sinA = sqrt(max(FloatP(1.f) - cosA * cosA, FloatP(0.f)));
        const FloatP sinB = sqrt(max(FloatP(1.f) - cosB * cosB, FloatP(0.f)));

        const Vector3fP nn(n.x(), n.y(), n.z());
        const Vector3fP aT = a - nn * cosA;
        const Vector3fP bT = b - nn * cosB;
        const FloatP dcos =
            dot(aT, bT) /
            max(sqrt(max(dot(aT, aT), FloatP(0.f))) *
                    sqrt(max(dot(bT, bT), FloatP(0.f))),
                EPS_DENOM);
        const MaskP phOk = (sinA > FloatP(1e-4f)) && (sinB > FloatP(1e-4f));
        const FloatP maxcos = select(phOk, max(dcos, FloatP(0.f)),
                                     FloatP(0.f));

        return c.A +
               c.B * maxcos * sinA * sinB /
                   max(max(abs(cosA), abs(cosB)), EPS_DENOM);
    }

} // namespace lux2

#endif // LUX2_ORENNAYAR_UTIL_H
