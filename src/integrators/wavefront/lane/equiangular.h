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

// Equiangular sampling of the scatter distance across a medium segment.

#ifndef LUX2_INTEGRATORS_LANE_EQUIANGULAR_H
#define LUX2_INTEGRATORS_LANE_EQUIANGULAR_H

#include "integrators/wavefront/lane/direct.h"
#include "integrators/wavefront/lane/lane_core.h"

namespace lux2
{
// Lets ForEachNeeLight draw from a private RNG stream.
struct RngSource
{
    RNGP *rng;
    MaskP m;
    FloatP
    Get1D(const UInt32P &) const
    {
        return rng->NextFloat(m);
    }
    Point2fP
    Get2D(const UInt32P &) const
    {
        const FloatP a = rng->NextFloat(m);
        const FloatP b = rng->NextFloat(m);
        return Point2fP(a, b);
    }
};

// Finite area lights only, so point/spot keep NEE.
inline MaskP
EquiHandles(const TileCtx &c, const UInt32P &lightIdx, const FloatP &infF,
            const MaskP &m)
{
    const FloatP area
        = enoki::gather<FloatP>(c.areaByLightIdx.data(), lightIdx, m);
    return m && (infF < FloatP(0.5f)) && (area > FloatP(0.f));
}

// Direct scattering over one medium segment.
inline SWCSpectrumP
EquiangularDirect(const TileCtx &ctx, const LaneCore &core, const Point3fP &o,
                  const Vector3fP &d, const FloatP &tMin, const FloatP &tEnd,
                  const UInt32P &medID, const MediumPtr &med,
                  const Int32P &bounce, const Int32P &depth, const MaskP &gate)
{
    SWCSpectrumP sum(0.f);

    const SpectrumWavelengthsP &sw = core.sw;
    RNGP rng = KeyedRNG(core.seed, core.sampleIdx, bounce, depth, UInt32P(0u),
                        UInt64P(0xE9A1u));
    const RngSource src{ &rng, gate };
    const UInt32P z(0u);

    ForEachNeeLight(
        ctx, src, gate, [&](uint32_t) { return z; }, NeeOneDims{ z, z, z },
        [&](const auto &light, const UInt32P &lightIdx, const UInt32P &key,
            const FloatP &infF, const FloatP &pSel, const Point2fP &u2,
            const FloatP &uc, const MaskP &la)
            {
                MaskP m = EquiHandles(ctx, lightIdx, infF, la);
                if (!any(m))
                    return;

                BSDFPtr unused(nullptr);
                DifferentialGeometryP ldg;
                ldg.p = Point3fP(0.f);
                ldg.n = Normal3fP(0.f, 0.f, 1.f);
                FloatP pdfArea(0.f);
                SWCSpectrumP Le(0.f);
                m = m && light->Sample_Le(sw, u2.x(), u2.y(), uc, &unused,
                                          &ldg, &pdfArea, &Le, m);
                if (!any(m))
                    return;

                // Equiangular distance along the segment.
                const Vector3fP toL(ldg.p - o);
                const FloatP delta = dot(toL, d);
                const Vector3fP perp = toL - d * delta;
                const FloatP D = max(sqrt(dot(perp, perp)), FloatP(1e-4f));
                const FloatP thA = atan((tMin - delta) / D);
                const FloatP thB = atan((tEnd - delta) / D);
                const FloatP xi = rng.NextFloat(m);
                const FloatP th = thA + (thB - thA) * xi;
                const FloatP t = min(max(delta + D * tan(th), tMin), tEnd);
                const FloatP pdfT
                    = D
                      / max((thB - thA) * (D * D + enoki::sqr(t - delta)),
                            FloatP(1e-20f));
                const Point3fP x = o + d * t;

                const Vector3fP seg(ldg.p - x);
                const FloatP r2 = dot(seg, seg);
                const FloatP dist = sqrt(r2);
                const Vector3fP wi = seg / max(dist, FloatP(EPS_DENOM));
                const FloatP cosL = -dot(ldg.n, wi);

                LiSample li;
                li.ok = m && (thB > thA) && (cosL > FloatP(0.f));
                li.p = ldg.p;
                li.wi = wi;
                li.n = ldg.n;
                li.dist = dist;
                li.tmax = ShortenForEmitter(dist);
                li.pdfPos = pdfArea;
                li.pdfL = pdfArea * pSel;
                li.Le = Le;
                if (!any(li.ok))
                    return;

                VertexP v;
                v.valid = li.ok;
                v.isMedium = li.ok;
                v.p = x;
                v.dg.p = x;
                v.dg.n = Normal3fP(0.f);
                v.dg.ng = Normal3fP(0.f);
                v.wo = -d;
                v.k = FloatP(0.f); // isotropic
                v.bsdf = BSDFPtr(nullptr);
                v.med = med;

                const ShadowRng sr{ core.seed,
                                    core.sampleIdx,
                                    bounce,
                                    depth,
                                    key | UInt32P(0x40000000u),
                                    SHADOW_SALT };
                const DirectEval de
                    = ShadeDirect(ctx.shadow, v, sw, li, sr,
                                  [&](const Vector3fP &) { return medID; });
                if (!any(de.ok))
                    return;

                // Transmittance along the eye segment, o -> x.
                const ShadowRng er{ core.seed,
                                    core.sampleIdx,
                                    bounce,
                                    depth,
                                    key | UInt32P(0x20000000u),
                                    SHADOW_SALT };
                const Occlusion eye
                    = Occlude(ctx.shadow, o, d, medID, t, sw, er, de.ok);

                // The geometric term (cosL / r^2).
                const SWCSpectrumP ss = med->SigmaS(sw, x, eye.ok);
                sum = sum + select(eye.ok,
                                   core.beta * eye.Tr * ss * de.ev.f * li.Le
                                       * de.Tr * cosL
                                       / max(r2 * pdfT * li.pdfL,
                                             FloatP(1e-20f)),
                                   SWCSpectrumP(0.f));
            });
    return sum;
}

} // namespace lux2

#endif // LUX2_INTEGRATORS_LANE_EQUIANGULAR_H
