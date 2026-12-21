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

#include "lights/spot.h"

#include "core/error.h"
#include "core/math/geometry.h"
#include "core/math/math.h"
#include "core/paramset.h"
#include "core/register.h"
#include "core/texture.h"
#include "lights/light_photometric.h"
#include "textures/constant.h"

#include <algorithm>
#include <cmath>
#include <enoki/array.h>

namespace lux2
{
    namespace
    {
        // Legacy quartic edge falloff given the cosine from the emission axis.
        // cosTotalWidth is the hard cone edge, cosFalloffStart the inner edge.
        inline FloatP FalloffFromCos(const FloatP &cosT, float cosTotalWidth,
                                     float cosFalloffStart)
        {
            const FloatP cF(cosTotalWidth), cS(cosFalloffStart);
            // delta = (cosT - cF) / (cS - cF), (conedeltaangle == 0 => cF == cS).
            const FloatP denom = cS - cF;
            const FloatP delta =
                select(denom > FloatP(0.f), (cosT - cF) / max(denom, EPS_DENOM),
                       FloatP(1.f));
            const FloatP d2 = delta * delta;
            const FloatP falloff = d2 * d2; // delta^4
            return select(cosT < cF, FloatP(0.f),
                          select(cosT >= cS, FloatP(1.f), falloff));
        }

        // Uniform sample of a cone of half angle cosTotalWidth about the unit axis.
        inline Vector3fP SampleCone(const Normal3fP &n, float cosTotalWidth,
                                    const FloatP &u1, const FloatP &u2)
        {
            const FloatP ct(FloatP(1.f) - u1 + u1 * FloatP(cosTotalWidth));
            const FloatP st = sqrt(max(FloatP(0.f), FloatP(1.f) - ct * ct));
            const FloatP phi = FloatP(2.f * PI) * u2;
            const Vector3fP nn(n.x(), n.y(), n.z());
            const auto basis = coordinate_system(nn);
            return fmadd(basis.first, st * cos(phi),
                         fmadd(basis.second, st * sin(phi), nn * ct));
        }
    } // namespace

    SpotLight::SpotLight(std::shared_ptr<ColorTexture> L, float baseGain,
                         float power, float efficacy, const Point3f &worldPos,
                         const Vector3f &axisWorld, const Transform &worldToLight,
                         float cosTotalWidth, float cosFalloffStart)
        : m_L(std::move(L)), m_pos(worldPos), m_axisWorld(axisWorld),
          m_worldToLight(worldToLight), m_cosTotalWidth(cosTotalWidth),
          m_cosFalloffStart(cosFalloffStart),
          m_conePdf(1.f / (2.f * PI * (1.f - cosTotalWidth))),
          m_emit(cosTotalWidth, cosFalloffStart,
                 1.f / (2.f * PI * (1.f - cosTotalWidth)))
    {
        // Legacy gainFactor = power*efficacy /
        //   (2*PI * Y * (1 - 0.5*(cosFalloffStart + cosTotalWidth))).
        const float dirAvg =
            1.f - 0.5f * (cosFalloffStart + cosTotalWidth);
        bool applied = false;
        const float gf = PhotometricGainFactor(
            power, efficacy, 2.f * PI, m_L->IntegratedLuminance(), applied,
            dirAvg);
        if (!applied && (power != 0.f || efficacy != 0.f))
            LOG(LUX_WARNING, LUX_SYSTEM)
                << "SpotLight: power/efficacy requested but emission "
                   "luminance is unknown; normalization skipped.";
        m_gain = baseGain * gf;
    }

    FloatP SpotLight::Falloff(const Vector3fP &wWorld) const
    {
        // Rotate the world direction into the light frame.
        const Vector3fP rot = m_worldToLight * wWorld;
        const FloatP cosT = rot.z() / max(norm(rot), FloatP(EPS_DENOM));
        return FalloffFromCos(cosT, m_cosTotalWidth, m_cosFalloffStart);
    }

    FloatP SpotLight::Pdf_LeDir(const Vector3fP &wFromLight,
                                MaskP active) const
    {
        const Vector3fP rot = m_worldToLight * wFromLight;
        const FloatP cosT = rot.z() / max(norm(rot), FloatP(EPS_DENOM));
        const MaskP in = active && (cosT >= FloatP(m_cosTotalWidth));
        return select(in, FloatP(m_conePdf), FloatP(0.f));
    }

    MaskP SpotLight::Sample_Li(const SpectrumWavelengthsP &sw,
                               const Point3fP &p, const Normal3fP &,
                               const FloatP &, const FloatP &, const FloatP &,
                               Point3fP *lightP, Vector3fP *wi,
                               Normal3fP *lightN, FloatP *pdf,
                               SWCSpectrumP *LeOut, MaskP,
                               MaskP active) const
    {
        const Point3fP lp(FloatP(m_pos.x()), FloatP(m_pos.y()),
                          FloatP(m_pos.z()));

        const Vector3fP delta(lp - p);
        const FloatP distSq = enoki::dot(delta, delta);
        const FloatP dist = enoki::sqrt(distSq);
        const Vector3fP w = delta / max(dist, FloatP(EPS_DENOM)); // p -> light

        // Valid when not degenerate and the receiver lies inside the cone.
        const FloatP fall = Falloff(-w);
        const MaskP valid =
            active && (dist > FloatP(EPS_DENOM)) && (fall > FloatP(0.f));

        enoki::masked(*lightP, active) = lp;
        enoki::masked(*wi, active) = w;
        enoki::masked(*lightN, active) = Normal3fP(FloatP(0.f));
        // Dirac positional pdf constant 1.
        enoki::masked(*pdf, active) = FloatP(1.f);

        const SWCSpectrumP base = m_L->Evaluate(DifferentialGeometryP(), sw,
                                                active);
        const FloatP invDistSq =
            select(distSq > FloatP(EPS_DENOM),
                   FloatP(1.f) / max(distSq, FloatP(EPS_DENOM)), FloatP(0.f));
        enoki::masked(*LeOut, active) =
            base * (FloatP(m_gain) * fall * invDistSq);

        return valid;
    }

    MaskP SpotLight::Sample_Le(const SpectrumWavelengthsP &sw,
                               const FloatP &, const FloatP &, const FloatP &,
                               BSDFPtr *bsdf, DifferentialGeometryP *dg,
                               FloatP *pdfArea, SWCSpectrumP *LeOut,
                               MaskP active) const
    {
        const Point3fP lp(FloatP(m_pos.x()), FloatP(m_pos.y()),
                          FloatP(m_pos.z()));

        DifferentialGeometryP d;
        d.p = lp;
        // The emission axis is the shading/geometric normal.
        d.n = Normal3fP(m_axisWorld.x(), m_axisWorld.y(), m_axisWorld.z());
        d.ng = d.n;
        d.entering = MaskP(false);
        d.uv_u = FloatP(0.f);
        d.uv_v = FloatP(0.f);
        *dg = d;

        enoki::masked(*bsdf, active) = BSDFPtr(&m_emit);
        // Dirac positional coefficient 1, so aF0 = selPdf.
        enoki::masked(*pdfArea, active) = FloatP(1.f);

        const SWCSpectrumP base = m_L->Evaluate(DifferentialGeometryP(), sw,
                                                active);
        enoki::masked(*LeOut, active) = base * FloatP(m_gain);
        return active;
    }

    float SpotLight::Power() const
    {
        // Legacy Lbase->Y() * gain * 2*PI * (1 - 0.5*(cosFalloffStart +
        // cosTotalWidth)).
        const std::optional<float> Y = m_L->IntegratedLuminance();
        const float dirAvg =
            1.f - 0.5f * (m_cosFalloffStart + m_cosTotalWidth);
        if (!Y.has_value())
            return m_gain;
        return 2.f * PI * (*Y) * m_gain * dirAvg;
    }

    // SpotEmissionBSDF

    void SpotLight::SpotEmissionBSDF::SampleF(
        const SpectrumWavelengthsP &sw, const Vector3fP &,
        const DifferentialGeometryP &dg, const FloatP &u0, const FloatP &u1,
        const FloatP &, BSDFSampleP *s, TransportMode mode, uint32_t typeMask,
        MaskP active) const
    {
        (void)sw;
        const MaskP ok =
            active && (mode == TransportMode::Importance) &&
            ((typeMask & uint32_t(BSDFType::DiffuseReflection)) != 0u);

        // Uniform cone sample about the emission axis.
        const Vector3fP wi = SampleCone(dg.n, m_cosTotalWidth, u0, u1);
        const FloatP cosT = dot(wi, dg.n);
        const FloatP fall = FalloffFromCos(cosT, m_cosTotalWidth,
                                           m_cosFalloffStart);

        enoki::masked(s->wi, ok) = wi;
        // f carries the falloff profile.
        enoki::masked(s->f, ok) = SWCSpectrumP(fall);
        enoki::masked(s->pdf, ok) = FloatP(m_conePdf);
        enoki::masked(s->eta, ok) = FloatP(1.f);
        enoki::masked(s->sampledType, ok) =
            UInt32P(uint32_t(BSDFType::DiffuseReflection));
        enoki::masked(s->specular, ok) = MaskP(false);
    }

    FloatP SpotLight::SpotEmissionBSDF::Pdf(
        const SpectrumWavelengthsP &sw, const Vector3fP &wi, const Vector3fP &,
        const DifferentialGeometryP &dg, uint32_t, TransportMode,
        MaskP active) const
    {
        (void)sw;
        const FloatP cosT = dot(wi, dg.n);
        return select(active && (cosT >= FloatP(m_cosTotalWidth)),
                      FloatP(m_conePdf), FloatP(0.f));
    }

    void SpotLight::SpotEmissionBSDF::Eval(
        const SpectrumWavelengthsP &sw, const Vector3fP &wi,
        const Vector3fP &, const DifferentialGeometryP &dg, TransportMode mode,
        BSDFEvalP *out, uint32_t typeMask, MaskP active) const
    {
        (void)mode;
        const FloatP cosT = dot(wi, dg.n);
        const FloatP fall =
            FalloffFromCos(cosT, m_cosTotalWidth, m_cosFalloffStart);
        enoki::masked(out->f, active) = SWCSpectrumP(fall);
        const FloatP p = Pdf(sw, wi, Vector3fP(0.f), dg, typeMask,
                             TransportMode::Importance, active);
        enoki::masked(out->pdf, active) = p;
        enoki::masked(out->pdfRev, active) = p;
    }

    std::shared_ptr<Light> SpotLight::CreateLight(const PluginContext &ctx)
    {
        const ParamSet &params = ctx.Params();

        // Emission color/texture.
        std::shared_ptr<ColorTexture> le;
        const std::string leName = params.FindTexture("L");
        if (!leName.empty() && ctx.colorTextures)
        {
            auto it = ctx.colorTextures->find(leName);
            if (it != ctx.colorTextures->end())
                le = it->second;
        }
        if (!le)
        {
            const RGBColor rgb = params.FindOneRGBColor("L", RGBColor(1.f));
            const RGBColorP rgbP(FloatP(rgb.r()), FloatP(rgb.g()),
                                 FloatP(rgb.b()));
            le = std::make_shared<ConstantColorTexture>(rgbP, /*illuminant=*/true);
        }

        const float gain = params.FindOneFloat("gain", 1.f);
        // Legacy SpotLight defaults.
        const float power = params.FindOneFloat("power", 0.f);
        const float efficacy = params.FindOneFloat("efficacy", 0.f);
        float coneangle = params.FindOneFloat("coneangle", 30.f);
        float conedelta = params.FindOneFloat("conedeltaangle", 5.f);

        // A zero (or negative) cone gives an infinite cone pdf and a degenerate
        // emission measure!
        coneangle = std::max(coneangle, 1e-3f);
        // Clamp the smooth region to [0, coneangle] so cosFalloffStart >=
        // cosTotalWidth and the falloff denominator stays positive.
        conedelta = std::clamp(conedelta, 0.f, coneangle);
        const float cosTotalWidth = std::cos(enoki::deg_to_rad(coneangle));
        const float cosFalloffStart =
            std::cos(enoki::deg_to_rad(coneangle - conedelta));

        // Build the light->world frame from `from`/`to`.
        const Point3f from = params.FindOnePoint("from", Point3f(0.f, 0.f, 0.f));
        const Point3f to = params.FindOnePoint("to", Point3f(0.f, 0.f, 1.f));
        const Vector3f dir = enoki::normalize(to - from);

        const auto [du, dv] = coordinate_system(dir);
        // Columns (du, dv, dir) map light space to world (rotation), then
        // translate to `from`.
        using Mat4 = Transform::Matrix;
        using Vec4 = Vector<float, 4>;
        const Mat4 rot = Mat4::from_cols(
            Vec4(du.x(), du.y(), du.z(), 0.f), Vec4(dv.x(), dv.y(), dv.z(), 0.f),
            Vec4(dir.x(), dir.y(), dir.z(), 0.f),
            Vec4(from.x(), from.y(), from.z(), 1.f));
        const Transform lightToWorld(rot);
        // World position and axis under the scene light transform.
        const Transform full = ctx.transform * lightToWorld;
        const Point3f worldPos = ctx.transform * from;
        const Vector3f axisWorld =
            enoki::normalize(full * Vector3f(0.f, 0.f, 1.f));
        const Transform worldToLight = full.inverse();

        auto light = std::make_shared<SpotLight>(
            std::move(le), gain, power, efficacy, worldPos, axisWorld,
            worldToLight, cosTotalWidth, cosFalloffStart);
        const float importance = params.FindOneFloat("importance", 1.f);
        light->SetImportance(importance);
        return light;
    }

    LUX2_REGISTER_LIGHT(SpotLight, "spot");

} // namespace lux2
