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

#ifndef LUX2_MATERIALS_SCHLICK_BRDF_UTIL_H
#define LUX2_MATERIALS_SCHLICK_BRDF_UTIL_H

#include "core/color/schlick_distribution.h"
#include "core/math/geometry.h"
#include "core/math/math.h"
#include "core/sampling.h"
#include "materials/coating_util.h"

#include <enoki/array.h>

namespace lux2
{
    // A reflection BxDF with a Lambertian diffuse base and a Schlick microfacet
    // coating with a combined pdf (|wi.z|/2pi + specPdf) ("glossy_lossy").
    namespace schlickbrdf
    {
        // One side's parameters.
        struct Side
        {
            SWCSpectrumP Rs;    // indexed, clamped specular reflectance
            SWCSpectrumP Alpha; // absorption coefficient (Ka)
            FloatP depth;
            bool multibounce;
        };

        // SchlickBRDF::SchlickFresnel == FresnelSlick == coating::slick.
        using coating::slick;

        // SchlickBRDF absorption where exp(-alpha * depth * (cosi + coso) /
        // (cosi * coso)) when depth > 0, else 1.
        inline SWCSpectrumP absorption(const SWCSpectrumP &alpha,
                                       const FloatP &depth, const FloatP &cosi,
                                       const FloatP &coso)
        {
            const FloatP den = max(cosi * coso, EPS_DENOM);
            const FloatP df = depth * (cosi + coso) / den;
            return select(depth > FloatP(0.f), exp(alpha * (-df)),
                          SWCSpectrumP(1.f));
        }

        // SchlickBRDF::SchlickD: G * Z * A / (4 pi cosi coso) plus the
        // multibounce interreflection term. With D = Z * A / pi this is
        // G * D / (4 cosi coso) + clamp((1 - G) / (4 pi cosi coso), 0, 1).
        inline FloatP schlickD(const SchlickDistribution &md,
                               const Vector3fP &woL, const Vector3fP &wiL,
                               const Vector3fP &H, bool multibounce)
        {
            const FloatP cosi = abs(wiL.z()), coso = abs(woL.z());
            const FloatP G = md.G(woL, wiL, H);
            const FloatP D = md.D(H);
            const FloatP cc = max(cosi * coso, EPS_DENOM);
            const FloatP base = G * D / (FloatP(4.f) * cc);
            const FloatP mb =
                multibounce
                    ? clamp((FloatP(1.f) - G) / (FloatP(4.f) * PI * cc),
                            FloatP(0.f), FloatP(1.f))
                    : FloatP(0.f);
            return base + mb;
        }

        // One side's SchlickBRDF::F at local (a, b).
        inline SWCSpectrumP fEvalSide(const Side &side,
                                      const SchlickDistribution &md,
                                      const SWCSpectrumP &Rd,
                                      const Vector3fP &a, const Vector3fP &b,
                                      bool backSide)
        {
            const FloatP cosi = abs(b.z()), coso = abs(a.z());
            Vector3fP H = a + b;
            H = H * rsqrt(max(dot(H, H), EPS_DENOM));
            const FloatP u = abs(dot(b, H));

            const SWCSpectrumP ab = absorption(side.Alpha, side.depth, cosi, coso);
            const SWCSpectrumP S = slick(side.Rs, u);
            const MaskP rsBlack = eq(side.Rs, FloatP(0.f));

            // Diffuse INV_PI * coso * a * Rd * (1 - S), or without the (1 - S)
            // filter when Rs is black.
            const SWCSpectrumP diffFilter =
                select(rsBlack, SWCSpectrumP(1.f), FloatP(1.f) - S);
            SWCSpectrumP f = INVPI * coso * ab * Rd * diffFilter;

            // Specular only when both vectors are on this side and Rs != 0.
            const MaskP above = (a.z() > FloatP(0.f)) && (b.z() > FloatP(0.f));
            const MaskP below = (a.z() < FloatP(0.f)) && (b.z() < FloatP(0.f));
            const MaskP specOk = !rsBlack && select(backSide, below, above);
            const FloatP D = schlickD(md, a, b, H, side.multibounce);
            f = f + select(specOk, coso * D * S, SWCSpectrumP(0.f));
            return f;
        }

        // Double sided F selected by the half-vector z sign.
        inline SWCSpectrumP fEvalDouble(const Side &front,
                                        const SchlickDistribution &mdFront,
                                        const Side &back,
                                        const SchlickDistribution &mdBack,
                                        const SWCSpectrumP &Rd,
                                        const Vector3fP &a, const Vector3fP &b)
        {
            Vector3fP H = a + b;
            H = H * rsqrt(max(dot(H, H), EPS_DENOM));
            const MaskP isFront = H.z() > FloatP(0.f);
            const SWCSpectrumP fF = fEvalSide(front, mdFront, Rd, a, b, false);
            const SWCSpectrumP fB = fEvalSide(back, mdBack, Rd, a, b, true);
            return select(isFront, fF, fB);
        }

        // Combined pdf (legacy SchlickDoubleSidedBRDF::Pdf) where
        // |wi.z|/2pi + D_side(H) / (8 pi |wo.H|), 0 across hemispheres.
        inline FloatP pdfEval(const SchlickDistribution &mdFront,
                              const SchlickDistribution &mdBack,
                              const Vector3fP &woL, const Vector3fP &wiL)
        {
            const MaskP sameHemi = woL.z() * wiL.z() > FloatP(0.f);
            Vector3fP H = woL + wiL;
            H = H * rsqrt(max(dot(H, H), EPS_DENOM));
            const MaskP isFront = H.z() > FloatP(0.f);
            const FloatP Dsel = select(isFront, mdFront.D(H), mdBack.D(H));
            const FloatP specPdf =
                Dsel / (FloatP(8.f) * max(abs(dot(woL, H)), EPS_DENOM));
            return select(sameHemi, abs(wiL.z()) * INV_TWOPI + specPdf,
                          FloatP(0.f));
        }

        // Sample the combined reflection lobe (legacy SchlickDoubleSidedBRDF::SampleF).
        inline void sample(const SchlickDistribution &mdFront,
                           const SchlickDistribution &mdBack,
                           const Vector3fP &woL, const FloatP &u1,
                           const FloatP &u2, Vector3fP *wiL, FloatP *pdfL,
                           MaskP *ok)
        {
            const MaskP backSide = woL.z() <= FloatP(0.f);
            // Legacy doubles u1 once at the top of SampleF; the diffuse branch
            // uses the doubled value, the microfacet branch uses (2*u1 - 1).
            const FloatP u1d = u1 * FloatP(2.f);
            const MaskP pickDiffuse = u1d < FloatP(1.f);

            // Cosine sample the hemisphere about local z.
            FloatP px, py;
            concentricSampleDisk(u1d, u2, &px, &py);
            Vector3fP wiD(px, py,
                          sqrt(max(FloatP(1.f) - px * px - py * py,
                                   FloatP(0.f))));
            enoki::masked(wiD, backSide) =
                Vector3fP(wiD.x(), wiD.y(), -wiD.z());

            // Sample H with the side's distribution, flip to
            // wo's hemisphere, reflect.
            const FloatP u1m = clamp(u1d - FloatP(1.f), FloatP(0.f),
                                     FloatP(1.f));
            Vector3fP whF;
            FloatP dF, pdfHF;
            mdFront.SampleH(u1m, u2, &whF, &dF, &pdfHF);
            Vector3fP whB;
            FloatP dB, pdfHB;
            mdBack.SampleH(u1m, u2, &whB, &dB, &pdfHB);
            Vector3fP wh = select(backSide, whB, whF);
            enoki::masked(wh, backSide) =
                Vector3fP(wh.x(), wh.y(), -wh.z());
            const FloatP cosWH = dot(woL, wh);
            const Vector3fP wiS = wh * (FloatP(2.f) * cosWH) - woL;

            const Vector3fP wi = select(pickDiffuse, wiD, wiS);

            // Combined density H == Normalize(wo + wi) for
            // both diffuse and microfacet.
            Vector3fP H = woL + wi;
            H = H * rsqrt(max(dot(H, H), EPS_DENOM));
            const FloatP Dsel = select(backSide, mdBack.D(H), mdFront.D(H));
            const FloatP specPdf =
                Dsel / (FloatP(8.f) * max(abs(dot(woL, H)), EPS_DENOM));
            const FloatP pdf = abs(wi.z()) * INV_TWOPI + specPdf;

            const MaskP sameHemi = woL.z() * wi.z() > FloatP(0.f);
            *wiL = wi;
            *pdfL = pdf;
            *ok = sameHemi && (pdf > FloatP(0.f));
        }

        // SchlickTranslucentBTDF is a cosine transmission into the opposite hemisphere
        // filtered by a sqrt of the two sided slick reflectance and dual absorption.

        // Legacy SchlickTranslucentBTDF::F at local (a, b).
        inline SWCSpectrumP btdfFEval(const SWCSpectrumP &Rd,
                                      const SWCSpectrumP &Rt, const Side &front,
                                      const Side &back, const Vector3fP &a,
                                      const Vector3fP &b)
        {
            const FloatP cosi = abs(b.z()), coso = abs(a.z());
            // H = Normalize(wi.x + wo.x, wi.y + wo.y, wi.z - wo.z), wi == b.
            Vector3fP H(b.x() + a.x(), b.y() + a.y(), b.z() - a.z());
            H = H * rsqrt(max(dot(H, H), EPS_DENOM));
            const FloatP u = abs(dot(b, H));
            const SWCSpectrumP S1 = slick(front.Rs, u);
            const SWCSpectrumP S2 = slick(back.Rs, u);
            SWCSpectrumP S =
                sqrt(max((FloatP(1.f) - S1) * (FloatP(1.f) - S2),
                         FloatP(0.f)));
            // Dual absorption depends on the sign of wi.z (b.z).
            const MaskP wiFront = b.z() > FloatP(0.f);
            const FloatP e1 =
                select(wiFront, -front.depth / max(cosi, EPS_DENOM),
                       -front.depth / max(coso, EPS_DENOM));
            const FloatP e2 =
                select(wiFront, -back.depth / max(coso, EPS_DENOM),
                       -back.depth / max(cosi, EPS_DENOM));
            S = S * exp(fmadd(front.Alpha, e1, back.Alpha * e2));
            return INVPI * coso * S * Rt * (FloatP(1.f) - Rd);
        }

        // Legacy SchlickTranslucentBTDF::Pdf |wi.z|/pi on the opposite
        // hemisphere from wo, else 0.
        inline FloatP btdfPdfEval(const Vector3fP &woL, const Vector3fP &wiL)
        {
            return select(woL.z() * wiL.z() > FloatP(0.f), FloatP(0.f),
                          abs(wiL.z()) * INVPI);
        }

        // Legacy SchlickTranslucentBTDF::SampleF cosine sample the hemisphere
        // about local z and mirror into the opposite hemisphere from wo.
        inline void btdfSample(const Vector3fP &woL, const FloatP &u1,
                               const FloatP &u2, Vector3fP *wiL, FloatP *pdfL,
                               MaskP *ok)
        {
            FloatP px, py;
            concentricSampleDisk(u1, u2, &px, &py);
            Vector3fP wi(px, py,
                         sqrt(max(FloatP(1.f) - px * px - py * py,
                                  FloatP(0.f))));
            // Force the opposite hemisphere from wo (legacy flips when wo.z > 0).
            enoki::masked(wi, woL.z() > FloatP(0.f)) =
                Vector3fP(wi.x(), wi.y(), -wi.z());
            const MaskP oppoHemi = woL.z() * wi.z() < FloatP(0.f);
            *wiL = wi;
            *pdfL = abs(wi.z()) * INVPI;
            *ok = oppoHemi && (*pdfL > FloatP(0.f));
        }

    } // namespace schlickbrdf
} // namespace lux2

#endif // LUX2_MATERIALS_SCHLICK_BRDF_UTIL_H
