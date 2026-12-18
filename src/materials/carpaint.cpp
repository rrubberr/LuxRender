/***************************************************************************
 *   Copyright (C) 1998-2026 by authors (see AUTHORS.txt)                  *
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

// Simulate car paint - adopted from Gunther et al, "Efficient Acquisition and
// Realistic Rendering of Car Paint", 2005.

#include "materials/carpaint.h"

#include "core/bsdf_util.h"
#include "core/color/schlick_distribution.h"
#include "core/dynload.h"
#include "core/material_util.h"
#include "core/math/math.h"
#include "core/paramset.h"
#include "core/register.h"
#include "core/sampling.h"

#include <enoki/array.h>

#include <array>
#include <string>

namespace lux2
{

    namespace
    {
        // Legacy BSDF WorldToLocal/LocalToWorld in (sn, tn, nn).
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

        inline SWCSpectrumP clamp01(const SWCSpectrumP &v)
        {
            return min(max(v, FloatP(0.f)), FloatP(1.f));
        }

        // FresnelSlick::Evaluate: r0 + (1 - r0) * (1 - cosi)^5.
        inline SWCSpectrumP slick(const SWCSpectrumP &r0, const FloatP &cosi)
        {
            const FloatP o = max(FloatP(1.f) - cosi, FloatP(0.f));
            return r0 + (FloatP(1.f) - r0) * (sqr(sqr(o)) * o);
        }

        // SchlickBRDF absorption exp(-alpha * depth * (cosi + coso) /
        // (cosi * coso)) when depth > 0, else 1.
        inline SWCSpectrumP baseAbsorption(const SWCSpectrumP &alpha,
                                           const FloatP &depth,
                                           const FloatP &cosi,
                                           const FloatP &coso)
        {
            const FloatP den = max(cosi * coso, EPS_DENOM);
            const FloatP df = depth * (cosi + coso) / den;
            return select(depth > FloatP(0.f), exp(alpha * (-df)),
                          SWCSpectrumP(1.f));
        }

        // One clearcoat layer: MicrofacetReflection(Ks_i, FresnelSlick(R_i),
        // SchlickDistribution(M_i^2, 0), oneSided = true).
        struct Layer
        {
            SWCSpectrumP R;
            FloatP r0;      // FresnelSlick normal incidence reflectance
            FloatP rough;   // SchlickDistribution roughness (m * m)
            MaskP present;  // legacy Ks_i.Filter(sw) > 0 && m_i > 0
        };

        // MicrofacetReflection::F at local (a, b) where a is the legacy wo
        // slot and b the legacy wi slot. oneSided rejects wh.z < 0.
        inline SWCSpectrumP layerFEval(const Layer &L, const Vector3fP &a,
                                       const Vector3fP &b)
        {
            const FloatP cosO = abs(a.z()), cosI = abs(b.z());
            Vector3fP wh = a + b;
            const FloatP len2 = dot(wh, wh);
            const MaskP valid = (cosO > FloatP(0.f)) && (cosI > FloatP(0.f)) &&
                                (len2 > FloatP(0.f));
            enoki::masked(wh, valid) = wh * rsqrt(max(len2, EPS_DENOM));
            const MaskP ok = valid && (wh.z() >= FloatP(0.f));
            const SchlickDistribution md(L.rough, FloatP(0.f));
            const FloatP cosThetaH = dot(b, wh);
            const SWCSpectrumP F = slick(L.r0, cosThetaH);
            const FloatP f =
                md.D(wh) * md.G(a, b, wh) / max(FloatP(4.f) * cosI, EPS_DENOM);
            return select(ok, f * (L.R * F), SWCSpectrumP(0.f));
        }

        // MicrofacetReflection::Pdf at local (a, b): D(wh) / (4 |dot(a, wh)|),
        // zero for a one-sided lobe with wh.z < 0.
        inline FloatP layerPdfEval(const Layer &L, const Vector3fP &a,
                                   const Vector3fP &b)
        {
            Vector3fP wh = a + b;
            const FloatP len2 = dot(wh, wh);
            const MaskP valid = (len2 > FloatP(0.f));
            enoki::masked(wh, valid) = wh * rsqrt(max(len2, EPS_DENOM));
            const SchlickDistribution md(L.rough, FloatP(0.f));
            const FloatP pdf =
                md.Pdf(wh) / (FloatP(4.f) * max(abs(dot(a, wh)), EPS_DENOM));
            return select(valid && (wh.z() >= FloatP(0.f)), pdf, FloatP(0.f));
        }

        // SchlickBRDF with Rs == 0: the diffuse branch only, i.e.
        // INV_PI * |a.z| * absorption * Kd (legacy wo slot is a).
        inline SWCSpectrumP baseFEval(const SWCSpectrumP &kd,
                                      const SWCSpectrumP &ka,
                                      const FloatP &depth, const Vector3fP &a,
                                      const Vector3fP &b)
        {
            const FloatP cosO = abs(a.z()), cosI = abs(b.z());
            const SWCSpectrumP ab = baseAbsorption(ka, depth, cosI, cosO);
            return INVPI * cosO * ab * kd;
        }

        // SchlickBRDF::Pdf with roughness 1 / anisotropy 0; the distribution
        // terms collapse to 1, leaving |wi.z| / (2 pi) + 1 / (8 pi |wo.H|).
        inline FloatP basePdfEval(const Vector3fP &a, const Vector3fP &b)
        {
            const MaskP sameHemi = a.z() * b.z() > FloatP(0.f);
            Vector3fP wh = a + b;
            const FloatP len2 = dot(wh, wh);
            const MaskP valid = sameHemi && (len2 > FloatP(0.f));
            enoki::masked(wh, valid) = wh * rsqrt(max(len2, EPS_DENOM));
            const FloatP pdf = abs(b.z()) * INV_TWOPI +
                               FloatP(1.f) /
                                   (FloatP(8.f) * PI *
                                    max(abs(dot(a, wh)), EPS_DENOM));
            return select(valid, pdf, FloatP(0.f));
        }

        // Preset paint datasets, from legacy carpaint.h.
        struct CarPaintData
        {
            const char *name;
            float kd[3], ks1[3], ks2[3], ks3[3];
            float r1, r2, r3;
            float m1, m2, m3;
        };

        constexpr CarPaintData CARPAINT_DATA[] = {
            {"ford f8",
             {0.0012f, 0.0015f, 0.0018f},
             {0.0049f, 0.0076f, 0.0120f},
             {0.0100f, 0.0130f, 0.0180f},
             {0.0070f, 0.0065f, 0.0077f},
             0.1500f, 0.0870f, 0.9000f,
             0.3200f, 0.1100f, 0.0130f},
            {"polaris silber",
             {0.0550f, 0.0630f, 0.0710f},
             {0.0650f, 0.0820f, 0.0880f},
             {0.1100f, 0.1100f, 0.1300f},
             {0.0080f, 0.0130f, 0.0150f},
             1.0000f, 0.9200f, 0.9000f,
             0.3800f, 0.1700f, 0.0130f},
            {"opel titan",
             {0.0110f, 0.0130f, 0.0150f},
             {0.0570f, 0.0660f, 0.0780f},
             {0.1100f, 0.1200f, 0.1300f},
             {0.0095f, 0.0140f, 0.0160f},
             0.8500f, 0.8600f, 0.9000f,
             0.3800f, 0.1700f, 0.0140f},
            {"bmw339",
             {0.0120f, 0.0150f, 0.0160f},
             {0.0620f, 0.0760f, 0.0800f},
             {0.1100f, 0.1200f, 0.1200f},
             {0.0083f, 0.0150f, 0.0160f},
             0.9200f, 0.8700f, 0.9000f,
             0.3900f, 0.1700f, 0.0130f},
            {"2k acrylack",
             {0.4200f, 0.3200f, 0.1000f},
             {0.0000f, 0.0000f, 0.0000f},
             {0.0280f, 0.0260f, 0.0060f},
             {0.0170f, 0.0075f, 0.0041f},
             1.0000f, 0.9000f, 0.1700f,
             0.8800f, 0.8000f, 0.0150f},
            {"white",
             {0.6100f, 0.6300f, 0.5500f},
             {2.6e-06f, 0.00031f, 3.1e-08f},
             {0.0130f, 0.0110f, 0.0083f},
             {0.0490f, 0.0420f, 0.0370f},
             0.0490f, 0.4500f, 0.1700f,
             1.0000f, 0.1500f, 0.0150f},
            {"blue",
             {0.0079f, 0.0230f, 0.1000f},
             {0.0011f, 0.0015f, 0.0019f},
             {0.0250f, 0.0300f, 0.0430f},
             {0.0590f, 0.0740f, 0.0820f},
             1.0000f, 0.0940f, 0.1700f,
             0.1500f, 0.0430f, 0.0200f},
            {"blue matte",
             {0.0099f, 0.0360f, 0.1200f},
             {0.0032f, 0.0045f, 0.0059f},
             {0.1800f, 0.2300f, 0.2800f},
             {0.0400f, 0.0490f, 0.0510f},
             1.0000f, 0.0460f, 0.1700f,
             0.1600f, 0.0750f, 0.0340f},
        };

        constexpr int CARPAINT_COUNT =
            int(sizeof(CARPAINT_DATA) / sizeof(CarPaintData));

        inline std::shared_ptr<ColorTexture> constColor(const float v[3])
        {
            return std::make_shared<ConstantColorTexture>(
                RGBColorP(FloatP(v[0]), FloatP(v[1]), FloatP(v[2])));
        }

        inline std::shared_ptr<FloatTexture> constFloat(float v)
        {
            return std::make_shared<ConstantTexture<FloatP>>(FloatP(v));
        }
    } // namespace

    void CarPaintMaterial::SampleF(const SpectrumWavelengthsP &sw,
                                   const Vector3fP &wo,
                                   const DifferentialGeometryP &dg,
                                   const FloatP &u0, const FloatP &u1,
                                   const FloatP &u3, BSDFSampleP *sample,
                                   TransportMode mode, uint32_t typeMask,
                                   MaskP active) const
    {
        if (none(active))
            return;

        // Legacy flags every lobe REFLECTION | GLOSSY (MicrofacetReflection
        // and SchlickBRDF alike), so a mask gates the material.
        const bool glossyIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;

        const Frame fr = makeFrame(dg);
        const Vector3fP woL = fr.toLocal(wo);

        // Coefficient resolution with the lordcrc clamps.
        const SWCSpectrumP kd = clamp01(m_Kd->Evaluate(dg, sw, active));
        const SWCSpectrumP ka = clamp01(m_Ka->Evaluate(dg, sw, active));
        const FloatP depth = m_depth->Evaluate(dg, sw, active);

        std::array<Layer, 3> layers;
        const std::array<const std::shared_ptr<ColorTexture> *, 3> ksT = {
            &m_Ks1, &m_Ks2, &m_Ks3};
        const std::array<const std::shared_ptr<FloatTexture> *, 3> rT = {
            &m_R1, &m_R2, &m_R3};
        const std::array<const std::shared_ptr<FloatTexture> *, 3> mT = {
            &m_M1, &m_M2, &m_M3};
        for (int i = 0; i < 3; ++i)
        {
            Layer &L = layers[i];
            L.R = clamp01((*ksT[i])->Evaluate(dg, sw, active));
            L.r0 = min(max((*rT[i])->Evaluate(dg, sw, active), FloatP(0.f)),
                       FloatP(1.f));
            const FloatP m = (*mT[i])->Evaluate(dg, sw, active);
            L.rough = m * m;
            L.present = (L.R > FloatP(0.f)) && (m > FloatP(0.f));
            if (!glossyIn)
                L.present = MaskP(false);
        }
        // The absorbing Lambertian base is added unconditionally.
        const MaskP presentBase = glossyIn;

        // Uniform selection weights where neither MicrofacetReflection nor
        // SchlickBRDF overrides BxDF::Weight(), which returns 1.
        const FloatP c1 = select(layers[0].present, FloatP(1.f), FloatP(0.f));
        const FloatP c2 = select(layers[1].present, FloatP(1.f), FloatP(0.f));
        const FloatP c3 = select(layers[2].present, FloatP(1.f), FloatP(0.f));
        const FloatP n = FloatP(1.f) + c1 + c2 + c3;
        const MaskP selOk = n > FloatP(0.f);

        // u3 *= totalWeight then scan in add order skipping absent lobes, i.e.
        // pick the floor(u3 * n)-th present component.
        const FloatP k = min(floor(u3 * n), n - FloatP(1.f));
        const MaskP pick1 = layers[0].present && eq(k, FloatP(0.f));
        const MaskP pick2 = layers[1].present && eq(k, c1);
        const MaskP pick3 = layers[2].present && eq(k, c1 + c2);
        const MaskP pickBase = presentBase && eq(k, c1 + c2 + c3);

        // Clear coat layers of SampleH then reflect about the half vector.
        std::array<Vector3fP, 3> wiLayer;
        std::array<SWCSpectrumP, 3> fNumLayer; // folded f times lobe pdf
        std::array<FloatP, 3> pdfLayer;
        std::array<MaskP, 3> okLayer;
        for (int i = 0; i < 3; ++i)
        {
            const Layer &L = layers[i];
            const SchlickDistribution md(L.rough, FloatP(0.f));
            Vector3fP whL;
            FloatP d, pdfH;
            md.SampleH(u0, u1, &whL, &d, &pdfH);
            enoki::masked(whL, whL.z() < FloatP(0.f)) = -whL;
            const Vector3fP wiL = fmadd(whL, FloatP(2.f) * dot(woL, whL),
                                        woL * (-FloatP(1.f)));
            const FloatP cosThetaH = dot(woL, whL);
            const FloatP G = md.G(woL, wiL, whL);
            const FloatP factor =
                d * abs(cosThetaH) / max(pdfH, EPS_DENOM) * G;
            // Radiance (legacy reverse=true) divides by |wo.z|, Importance by
            // |wi.z|.
            const FloatP denom =
                mode == TransportMode::Radiance ? abs(woL.z()) : abs(wiL.z());
            pdfLayer[i] =
                pdfH / (FloatP(4.f) * max(abs(cosThetaH), EPS_DENOM));
            // MultiBSDF accumulates f_lobe * pdf_lobe for the picked lobe, so
            // the lobe's value must be multiplied back.
            fNumLayer[i] = factor / max(denom, EPS_DENOM) *
                           (L.R * slick(L.r0, cosThetaH)) * pdfLayer[i];
            okLayer[i] = (woL.z() > FloatP(0.f)) &&
                         (woL.z() * wiL.z() > FloatP(0.f)) &&
                         (pdfLayer[i] > FloatP(0.f));
            wiLayer[i] = wiL;
        }

        // Base SchlickBRDF with half cosine / half "specular" sampling.
        const FloatP u = u0 * FloatP(2.f);
        const MaskP useDiffuse = u < FloatP(1.f);

        FloatP px, py;
        concentricSampleDisk(u, u1, &px, &py);
        Vector3fP wiDiffL(px, py,
                          sqrt(max(FloatP(1.f) - px * px - py * py,
                                   FloatP(0.f))));
        enoki::masked(wiDiffL, woL.z() < FloatP(0.f)) =
            Vector3fP(wiDiffL.x(), wiDiffL.y(), -wiDiffL.z());
        Vector3fP hDiffL = woL + wiDiffL;
        hDiffL = hDiffL * rsqrt(max(dot(hDiffL, hDiffL), EPS_DENOM));

        const FloatP v = u - FloatP(1.f);
        const FloatP cosTheta = sqrt(v);
        const FloatP sinTheta = sqrt(max(FloatP(1.f) - v, FloatP(0.f)));
        const FloatP phi = FloatP(2.f) * PI * u1;
        Vector3fP hSpecL(sinTheta * cos(phi), sinTheta * sin(phi), cosTheta);
        enoki::masked(hSpecL, woL.z() < FloatP(0.f)) =
            Vector3fP(hSpecL.x(), hSpecL.y(), -hSpecL.z());
        const Vector3fP wiSpecL =
            fmadd(hSpecL, FloatP(2.f) * dot(woL, hSpecL),
                  woL * (-FloatP(1.f)));

        const Vector3fP wiBaseL = select(useDiffuse, wiDiffL, wiSpecL);
        const Vector3fP hBaseL = select(useDiffuse, hDiffL, hSpecL);
        const FloatP pdfBase = abs(wiBaseL.z()) * INV_TWOPI +
                               FloatP(1.f) / (FloatP(8.f) * PI *
                                              max(abs(dot(woL, hBaseL)),
                                                  EPS_DENOM));
        // The |cos| sits on the sampled direction in Radiance mode
        // (legacy calls F(sw, wi=sampled, wo=known) when reverse=true).
        const FloatP cosO =
            mode == TransportMode::Radiance ? abs(wiBaseL.z()) : abs(woL.z());
        const FloatP cosI =
            mode == TransportMode::Radiance ? abs(woL.z()) : abs(wiBaseL.z());
        const SWCSpectrumP fNumBase =
            INVPI * cosO * baseAbsorption(ka, depth, cosI, cosO) * kd;
        const MaskP okBase = (woL.z() * wiBaseL.z() > FloatP(0.f)) &&
                             (pdfBase > FloatP(0.f));

        // Apply the pick.
        const Vector3fP wiL =
            select(pick1, wiLayer[0],
                   select(pick2, wiLayer[1],
                          select(pick3, wiLayer[2], wiBaseL)));
        const SWCSpectrumP fNum =
            select(pick1, fNumLayer[0],
                   select(pick2, fNumLayer[1],
                          select(pick3, fNumLayer[2], fNumBase)));
        const FloatP pdfLobe =
            select(pick1, pdfLayer[0],
                   select(pick2, pdfLayer[1],
                          select(pick3, pdfLayer[2], pdfBase)));
        const MaskP okLobe =
            select(pick1, okLayer[0],
                   select(pick2, okLayer[1],
                          select(pick3, okLayer[2], okBase)));

        // The unpicked lobes are accumulated; in Radiance mode the legacy wo
        // slot holds the sampled direction, in Importance the known one.
        const bool rad = mode == TransportMode::Radiance;
        const Vector3fP slotA = rad ? wiL : woL;
        const Vector3fP slotB = rad ? woL : wiL;

        SWCSpectrumP sumF(0.f);
        FloatP sumPdf = pdfLobe;
        for (int i = 0; i < 3; ++i)
        {
            // The picked lobe is already accounted for by fNum/pdfLobe; every
            // other *present* lobe contributes its F and its pdf.
            const MaskP picked =
                i == 0 ? pick1 : (i == 1 ? pick2 : pick3);
            const MaskP other = layers[i].present && !picked;
            sumF = select(other,
                          sumF + layerFEval(layers[i], slotA, slotB), sumF);
            sumPdf =
                select(other, sumPdf + layerPdfEval(layers[i], woL, wiL),
                       sumPdf);
        }
        // The base is an "other" lobe iff it was NOT the picked component.
        const MaskP otherBase = presentBase && !pickBase;
        sumF = select(otherBase,
                      sumF + baseFEval(kd, ka, depth, slotA, slotB), sumF);
        sumPdf = select(otherBase, sumPdf + basePdfEval(woL, wiL), sumPdf);

        // MultiBSDF mixture correction where f = (f_lobe * pdf_lobe + sum F) /
        // (mixture pdf).
        const FloatP pdf = sumPdf / max(n, EPS_DENOM);
        SWCSpectrumP f = (fNum + sumF) / max(pdf, EPS_DENOM);

        const Vector3fP wi = fr.toWorld(wiL);

        // ng side test.
        const FloatP st = sideTest(wo, wi, dg);
        const MaskP ok = active && glossyIn && selOk && okLobe &&
                         (st > FloatP(0.f)) && (pdf > FloatP(0.f));
        f = select(ok, f * modeJacobian(mode, st), SWCSpectrumP(0.f));
        f = applyEnergyCap(f, m_energyCap);

        enoki::masked(sample->wi, active) = wi;
        enoki::masked(sample->f, active) = f;
        enoki::masked(sample->pdf, active) = select(ok, pdf, FloatP(0.f));
        enoki::masked(sample->eta, active) = FloatP(1.f);
        enoki::masked(sample->sampledType, active) =
            UInt32P(uint32_t(BSDFType::GlossyReflection));
        enoki::masked(sample->specular, active) = MaskP(false);
    }

    FloatP CarPaintMaterial::Pdf(const SpectrumWavelengthsP &sw,
                                 const Vector3fP &wi, const Vector3fP &wo,
                                 const DifferentialGeometryP &dg,
                                 uint32_t typeMask, TransportMode,
                                 MaskP active) const
    {
        // Legacy MultiBSDF::Pdf is the weight normalised mixture and all four
        // lobes carry Weight() == 1 so this is their plain mean.
        const bool glossyIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;
        if (!glossyIn)
            return FloatP(0.f);

        const Frame fr = makeFrame(dg);
        const Vector3fP woL = fr.toLocal(wo), wiL = fr.toLocal(wi);

        FloatP sum = basePdfEval(woL, wiL);
        FloatP n = FloatP(1.f);

        const std::array<const std::shared_ptr<ColorTexture> *, 3> ksT = {
            &m_Ks1, &m_Ks2, &m_Ks3};
        const std::array<const std::shared_ptr<FloatTexture> *, 3> mT = {
            &m_M1, &m_M2, &m_M3};
        for (int i = 0; i < 3; ++i)
        {
            const SWCSpectrumP R = clamp01((*ksT[i])->Evaluate(dg, sw, active));
            const FloatP m = (*mT[i])->Evaluate(dg, sw, active);
            const MaskP present = (R > FloatP(0.f)) && (m > FloatP(0.f));
            const Layer L{R, FloatP(0.f), m * m, present};
            sum = select(present, sum + layerPdfEval(L, woL, wiL), sum);
            n = select(present, n + FloatP(1.f), n);
        }
        return sum / max(n, EPS_DENOM);
    }

    void CarPaintMaterial::Eval(const SpectrumWavelengthsP &sw,
                                const Vector3fP &wi, const Vector3fP &wo,
                                const DifferentialGeometryP &dg,
                                TransportMode mode, BSDFEvalP *out,
                                uint32_t typeMask, MaskP active) const
    {
        if (none(active))
            return;

        const bool glossyIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;

        // Legacy NEE calls MultiBSDF::F(sw, woW = light, wiW = eye,
        // reverse = true).
        const Frame fr = makeFrame(dg);
        const Vector3fP lightL = fr.toLocal(wi), eyeL = fr.toLocal(wo);

        const SWCSpectrumP kd = clamp01(m_Kd->Evaluate(dg, sw, active));
        const SWCSpectrumP ka = clamp01(m_Ka->Evaluate(dg, sw, active));
        const FloatP depth = m_depth->Evaluate(dg, sw, active);

        SWCSpectrumP f = baseFEval(kd, ka, depth, lightL, eyeL);
        FloatP n = FloatP(1.f);
        FloatP sumFwd = basePdfEval(eyeL, lightL);
        FloatP sumRev = basePdfEval(lightL, eyeL);

        const std::array<const std::shared_ptr<ColorTexture> *, 3> ksT = {
            &m_Ks1, &m_Ks2, &m_Ks3};
        const std::array<const std::shared_ptr<FloatTexture> *, 3> rT = {
            &m_R1, &m_R2, &m_R3};
        const std::array<const std::shared_ptr<FloatTexture> *, 3> mT = {
            &m_M1, &m_M2, &m_M3};
        for (int i = 0; i < 3; ++i)
        {
            const SWCSpectrumP R = clamp01((*ksT[i])->Evaluate(dg, sw, active));
            const FloatP r0 =
                min(max((*rT[i])->Evaluate(dg, sw, active), FloatP(0.f)),
                    FloatP(1.f));
            const FloatP m = (*mT[i])->Evaluate(dg, sw, active);
            MaskP present = (R > FloatP(0.f)) && (m > FloatP(0.f));
            if (!glossyIn)
                present = MaskP(false);
            const Layer L{R, r0, m * m, present};
            f = select(present, f + layerFEval(L, lightL, eyeL), f);
            sumFwd = select(present, sumFwd + layerPdfEval(L, eyeL, lightL),
                            sumFwd);
            sumRev = select(present, sumRev + layerPdfEval(L, lightL, eyeL),
                            sumRev);
            n = select(present, n + FloatP(1.f), n);
        }
        // Legacy flags every lobe REFLECTION | GLOSSY, so a typeMask without
        // GlossyReflection matches no component.
        if (!glossyIn)
        {
            f = SWCSpectrumP(0.f);
            sumFwd = FloatP(0.f);
            sumRev = FloatP(0.f);
        }

        // Legacy MultiBSDF::F side test dot(wiW = eye, ng) / dot(woW = light,
        // ng); st < 0 drops the BRDFs and st == 0 rejects everything.
        const FloatP st = sideTest(wi, wo, dg);
        f = select(active && (st > FloatP(0.f)), f * modeJacobian(mode, st),
                   SWCSpectrumP(0.f));
        // Relative mode is SampleF-only; Eval keeps absolute-only.
        f = applyEnergyCap(f, m_energyCap, MaskP(true), false);

        enoki::masked(out->f, active) = f;
        enoki::masked(out->pdf, active) = sumFwd / max(n, EPS_DENOM);
        enoki::masked(out->pdfRev, active) = sumRev / max(n, EPS_DENOM);
    }

    std::shared_ptr<Material> CarPaintMaterial::CreateMaterial(
        const PluginContext &ctx)
    {
        const ParamSet &params = ctx.Params();
        const std::string paintname = params.FindOneString("name", "");

        std::shared_ptr<ColorTexture> Kd, Ks1, Ks2, Ks3;
        std::shared_ptr<FloatTexture> R1, R2, R3, M1, M2, M3;

        if (paintname.empty())
        {
            // No preset name so read the material properties directly, with the
            // Ford F8 dataset as the default.
            const CarPaintData &d = CARPAINT_DATA[0];
            Kd = getColorTex(ctx, "Kd",
                             RGBColor(d.kd[0], d.kd[1], d.kd[2]));
            Ks1 = getColorTex(ctx, "Ks1",
                              RGBColor(d.ks1[0], d.ks1[1], d.ks1[2]));
            Ks2 = getColorTex(ctx, "Ks2",
                              RGBColor(d.ks2[0], d.ks2[1], d.ks2[2]));
            Ks3 = getColorTex(ctx, "Ks3",
                              RGBColor(d.ks3[0], d.ks3[1], d.ks3[2]));
            R1 = getFloatTex(ctx, "R1", d.r1);
            R2 = getFloatTex(ctx, "R2", d.r2);
            R3 = getFloatTex(ctx, "R3", d.r3);
            M1 = getFloatTex(ctx, "M1", d.m1);
            M2 = getFloatTex(ctx, "M2", d.m2);
            M3 = getFloatTex(ctx, "M3", d.m3);
        }
        else
        {
            // Pick from the presets falling back to the first on no match.
            int i = 0;
            for (; i < CARPAINT_COUNT; ++i)
            {
                if (paintname == CARPAINT_DATA[i].name)
                    break;
            }
            if (i >= CARPAINT_COUNT)
                i = 0;
            const CarPaintData &d = CARPAINT_DATA[i];
            Kd = constColor(d.kd);
            Ks1 = constColor(d.ks1);
            Ks2 = constColor(d.ks2);
            Ks3 = constColor(d.ks3);
            R1 = constFloat(d.r1);
            R2 = constFloat(d.r2);
            R3 = constFloat(d.r3);
            M1 = constFloat(d.m1);
            M2 = constFloat(d.m2);
            M3 = constFloat(d.m3);
        }

        auto Ka = getColorTex(ctx, "Ka", RGBColor(0.f));
        auto d = getFloatTex(ctx, "d", 0.f);
        auto bumpMap = getBumpTex(ctx);
        // Biased per bounce throughput cap (0 = off). Optional firefly guard.
        const float energyCap = ctx.Params().FindOneFloat("energycap", 0.f);

        return std::make_shared<CarPaintMaterial>(
            std::move(Kd), std::move(Ka), std::move(d), std::move(Ks1),
            std::move(Ks2), std::move(Ks3), std::move(R1), std::move(R2),
            std::move(R3), std::move(M1), std::move(M2), std::move(M3),
            std::move(bumpMap), energyCap);
    }

    LUX2_REGISTER_MATERIAL(CarPaintMaterial, "carpaint");

} // namespace lux2
