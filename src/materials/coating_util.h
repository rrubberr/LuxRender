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

#ifndef LUX2_MATERIALS_COATING_UTIL_H
#define LUX2_MATERIALS_COATING_UTIL_H

#include "core/color/schlick_distribution.h"
#include "core/math/geometry.h"
#include "core/math/math.h"

#include <enoki/array.h>

namespace lux2
{
    namespace coating
    {
        // Microfacet runs in WorldToLocal/LocalToWorld in (sn, tn, nn) frame.
        struct Frame
        {
            Vector3fP sn, tn, nn;
            Vector3fP toLocal(const Vector3fP &w) const
            {
                return Vector3fP(dot(w, sn), dot(w, tn), dot(w, nn));
            }
            Vector3fP toWorld(const Vector3fP &v) const
            {
                return fmadd(sn, v.x(), fmadd(tn, v.y(), nn * v.z()));
            }
        };

        inline Frame makeFrame(const DifferentialGeometryP &dg)
        {
            return {Vector3fP(dg.dp_ds.x(), dg.dp_ds.y(), dg.dp_ds.z()),
                    Vector3fP(dg.dp_dt.x(), dg.dp_dt.y(), dg.dp_dt.z()),
                    Vector3fP(dg.n.x(), dg.n.y(), dg.n.z())};
        }

        // FresnelSlick::Evaluate: r0 + (1 - r0) * (1 - cosi)^5.
        inline SWCSpectrumP slick(const SWCSpectrumP &r0, const FloatP &cosi)
        {
            const FloatP g = sqr(sqr(max(FloatP(1.f) - cosi, FloatP(0.f)))) *
                             max(FloatP(1.f) - cosi, FloatP(0.f));
            return r0 + (FloatP(1.f) - r0) * g;
        }

        // SchlickBSDF::CoatingWeight: 0.5 * (1 + S(|wo.z|)) on the front side
        // only.
        inline FloatP coatingWeight(const SWCSpectrumP &r0, const FloatP &woZ)
        {
            return select(woZ > FloatP(0.f),
                          FloatP(0.5f) * (FloatP(1.f) + slick(r0, abs(woZ))),
                          FloatP(0.f));
        }

        // SchlickBSDF::CoatingAbsorption: exp(-alpha * depth * (cosi+coso) /
        // (cosi*coso)) when depth > 0, else 1.
        inline SWCSpectrumP coatingAbsorption(const SWCSpectrumP &alpha,
                                              const FloatP &depth,
                                              const FloatP &cosi,
                                              const FloatP &coso)
        {
            const FloatP den = max(cosi * coso, EPS_DENOM);
            const FloatP df = depth * (cosi + coso) / den;
            return select(depth > FloatP(0.f), exp(alpha * (-df)),
                          SWCSpectrumP(1.f));
        }

        // SchlickBSDF::CoatingF evaluated at local (a, b).
        inline SWCSpectrumP coatingFEval(const SchlickDistribution &md,
                                         const SWCSpectrumP &r0, bool multibounce,
                                         const Vector3fP &a, const Vector3fP &b)
        {
            const FloatP coso = abs(a.z()), cosi = abs(b.z());
            Vector3fP wh = a + b;
            const FloatP len2 = dot(wh, wh);
            const MaskP valid = (a.z() > FloatP(0.f)) && (b.z() > FloatP(0.f)) &&
                                (len2 > FloatP(0.f));
            enoki::masked(wh, valid) = wh * rsqrt(max(len2, EPS_DENOM));

            const FloatP u = abs(dot(b, wh));
            const FloatP G = md.G(a, b, wh);
            const FloatP mb = multibounce
                                  ? coso * clamp((FloatP(1.f) - G) /
                                                     max(FloatP(4.f) * cosi *
                                                             coso,
                                                         EPS_DENOM),
                                                 FloatP(0.f), FloatP(1.f))
                                  : FloatP(0.f);
            const FloatP factor =
                md.D(wh) * G / max(FloatP(4.f) * cosi, EPS_DENOM) + mb;
            return select(valid, factor * slick(r0, u), SWCSpectrumP(0.f));
        }

        // SchlickBSDF::CoatingPdf: D(wh) / (4 |dot(a, wh)|) on the front side.
        inline FloatP coatingPdfEval(const SchlickDistribution &md,
                                     const Vector3fP &a, const Vector3fP &b)
        {
            Vector3fP wh = a + b;
            const FloatP len2 = dot(wh, wh);
            const MaskP valid = (a.z() > FloatP(0.f)) && (b.z() > FloatP(0.f)) &&
                                (len2 > FloatP(0.f));
            enoki::masked(wh, valid) = wh * rsqrt(max(len2, EPS_DENOM));
            const FloatP pdf =
                md.Pdf(wh) / (FloatP(4.f) * max(abs(dot(a, wh)), EPS_DENOM));
            return select(valid, pdf, FloatP(0.f));
        }
    } // namespace coating
} // namespace lux2

#endif // LUX2_MATERIALS_COATING_UTIL_H
