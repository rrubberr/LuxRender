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

#include "lights/infinite.h"

#include "core/bsdf_type.h"
#include "core/color/color.h"
#include "core/dynload.h"
#include "core/envmapping.h"
#include "core/error.h"
#include "core/imageio/readimage.h"
#include "core/math/math.h"
#include "core/paramset.h"
#include "core/register.h"

#include <algorithm>
#include <cmath>
#include <enoki/array.h>

namespace lux2
{
    namespace
    {
        // Finite guard along the sampled direction so lightP stays finite.
        constexpr float KEnvGuard = 1e18f;

        // Drop negatives, NaN, and inf.
        inline float ClampTexel(float v)
        {
            if (!(v > 0.f)) // catches negative and NaN
                return 0.f;
            return v == INF_F ? 0.f : v;
        }

        // Inset used to keep the latlong t coordinate off the poles so bilinear
        // filtering never blends the bottom row into the zenith.
        constexpr float kPoleEps = 1e-4f;
    } // namespace

    InfiniteLight::InfiniteLight(
        const RGBColorP &tint, std::shared_ptr<MIPMap> map, float gain,
        float gamma, const Transform &worldToLight,
        std::shared_ptr<const Distribution2D> distrib)
        : m_tint(tint), m_map(std::move(map)), m_gain(gain), m_gamma(gamma),
          m_worldToLight(worldToLight), m_distrib(std::move(distrib))
    {
        // Mean illuminance Y for Power()/strategy weighting.
        float y = RGBIlluminanceY(RGBColor(m_tint.r()[0], m_tint.g()[0],
                                           m_tint.b()[0]));
        if (m_map)
            y *= ComputeMapMean();
        m_meanY = y * m_gain;
    }

    float InfiniteLight::ComputeMapMean() const
    {
        if (!m_map)
            return 1.f;
        // Grid average of the gamma shaped WMean. 64x32 is plenty for a scalar
        // weighting hint and cheap at load time.
        constexpr int NU = 64, NV = 32;
        double sum = 0.0;
        for (int j = 0; j < NV; ++j)
        {
            const float t =
                (float(j) + 0.5f) / float(NV); // already off the exact poles
            for (int i = 0; i < NU; ++i)
            {
                const float s = (float(i) + 0.5f) / float(NU);
                float rgb[3];
                m_map->LookupRGB(s, t, 0.f, rgb);
                const float r = std::pow(ClampTexel(rgb[0]), m_gamma);
                const float g = std::pow(ClampTexel(rgb[1]), m_gamma);
                const float b = std::pow(ClampTexel(rgb[2]), m_gamma);
                sum += REC709_LUMA_R * r + REC709_LUMA_G * g +
                       REC709_LUMA_B * b;
            }
        }
        const double mean = sum / double(NU * NV);
        return mean > 0.0 ? float(mean) : 1.f;
    }

    FloatP InfiniteLight::DirPdf(const Vector3fP &wWorld, MaskP active) const
    {
        if (!m_distrib)
            return enoki::select(active, FloatP(INV_FOURPI), FloatP(0.f));

        // Rotate the world direction into environment space
        // and recover its latlong uv + Jacobian.
        const Vector3fP rot = m_worldToLight * wWorld;
        const FloatP lenSq = enoki::dot(rot, rot);
        const MaskP good = active && (lenSq > FloatP(EPS_DENOM));
        const FloatP invLen =
            select(good, FloatP(1.f) / sqrt(max(lenSq, FloatP(EPS_DENOM))),
                   FloatP(0.f));
        const Vector3fP w(rot.x() * invLen, rot.y() * invLen, rot.z() * invLen);

        FloatP s, t, pdfMap;
        ToLatLong(w, &s, &t, &pdfMap);
        t = clamp(t, FloatP(kPoleEps), FloatP(1.f - kPoleEps));

        alignas(64) float sA[PACKET_WIDTH], tA[PACKET_WIDTH],
            pmA[PACKET_WIDTH];
        enoki::store_unaligned(sA, s);
        enoki::store_unaligned(tA, t);
        enoki::store_unaligned(pmA, pdfMap);
        // WARNING: on AVX-512 MaskP is a KMask whose store writes only 2 bytes
        // (the __mmask16), leaving the rest of a uint32 array garbage!
        alignas(64) uint32_t actA[PACKET_WIDTH];
        enoki::store_unaligned(actA,
                               enoki::select(active, UInt32P(1u), UInt32P(0u)));

        // Direction density of uvDistrib.Pdf(s,t) * |d(uv)/d(w)|.
        alignas(64) float out[PACKET_WIDTH];
        for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (actA[i] == 0u || !(pmA[i] > 0.f))
            {
                out[i] = 0.f;
                continue;
            }
            out[i] = m_distrib->Pdf(sA[i], tA[i]) * pmA[i];
        }
        return enoki::load_unaligned<FloatP>(out);
    }

    std::shared_ptr<const Distribution2D>
    InfiniteLight::BuildDistribution(const MIPMap &map, float gamma,
                                     uint32_t maxRes)
    {
        // Round up to a power of two (legacy Ceil2UInt).
        auto ceilPow2 = [](uint32_t v) -> uint32_t
        {
            uint32_t p = 1;
            while (p < v)
                p <<= 1;
            return p;
        };

        uint32_t nu = std::max(2, map.USize());
        uint32_t nv = std::max(2, map.VSize());
        // Downscale the grid so its long side is ~maxRes (legacy imapmaxres).
        if (nu > maxRes || nv > maxRes)
        {
            const uint32_t m = std::max(nu, nv);
            nu = ceilPow2(uint32_t(float(nu) * float(maxRes) / float(m)));
            nv = ceilPow2(uint32_t(float(nv) * float(maxRes) / float(m)));
        }

        // Weight each cell by gamma-shaped luminance / latlong Jacobian.
        const int ss =
            std::max(2, 2 * int(std::ceil(float(map.USize()) / float(nu))));
        std::vector<float> img(size_t(nu) * nv, 0.f);
        for (uint32_t v = 0; v < nv; ++v)
        {
            for (uint32_t u = 0; u < nu; ++u)
            {
                float acc = 0.f;
                for (int b = 0; b < ss; ++b)
                {
                    const float t =
                        enoki::clamp((float(v) + (float(b) + 0.5f) / float(ss)) /
                                         float(nv),
                                     kPoleEps, 1.f - kPoleEps);
                    for (int a = 0; a < ss; ++a)
                    {
                        const float s =
                            (float(u) + (float(a) + 0.5f) / float(ss)) /
                            float(nu);
                        FloatP pm;
                        FromLatLong(FloatP(s), FloatP(t), &pm);
                        alignas(64) float pmA[PACKET_WIDTH];
                        enoki::store_unaligned(pmA, pm);
                        if (!(pmA[0] > 0.f))
                            continue; // pole so zero solid angle density
                        const float wmean =
                            map.LookupFloat(TexChannel::WMean, s, t, 0.f);
                        const float y = std::pow(ClampTexel(wmean), gamma);
                        acc += y / pmA[0];
                    }
                }
                img[size_t(v) * nu + u] = acc / float(ss * ss);
            }
        }
        return std::make_shared<const Distribution2D>(&img[0], nu, nv);
    }

    SWCSpectrumP InfiniteLight::EvalDir(const Vector3fP &wWorld,
                                        const SpectrumWavelengthsP &sw,
                                        MaskP active) const
    {
        // Rotate the world direction into environment space.
        const Vector3fP rot = m_worldToLight * wWorld;
        const FloatP lenSq = enoki::dot(rot, rot);
        const MaskP goodDir = active && (lenSq > FloatP(EPS_DENOM));
        const FloatP invLen = select(goodDir,
                                     FloatP(1.f) /
                                         sqrt(max(lenSq, FloatP(EPS_DENOM))),
                                     FloatP(0.f));
        const Vector3fP w(rot.x() * invLen, rot.y() * invLen,
                          fmadd(rot.z(), invLen, select(goodDir, FloatP(0.f),
                                                        FloatP(1.f))));

        if (!m_map)
        {
            // Constant tint reconstruct an illuminant spectrum and scale.
            return RGBToSmitsSPD(m_tint, sw, /*illuminant=*/true) *
                   FloatP(m_gain);
        }

        // Direction -> latlong uv.
        FloatP s, t;
        ToLatLong(w, &s, &t);
        t = clamp(t, FloatP(kPoleEps), FloatP(1.f - kPoleEps));

        alignas(64) float sArr[PACKET_WIDTH], tArr[PACKET_WIDTH];
        enoki::store_unaligned(sArr, s);
        enoki::store_unaligned(tArr, t);

        // WARNING: a raw KMask store writes only 2 bytes on AVX-512.
        alignas(64) uint32_t actArr[PACKET_WIDTH];
        enoki::store_unaligned(actArr,
                               enoki::select(active, UInt32P(1u), UInt32P(0u)));

        alignas(64) float rArr[PACKET_WIDTH], gArr[PACKET_WIDTH],
            bArr[PACKET_WIDTH];
        for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            // Skip inactive lanes.
            if (actArr[i] == 0u)
            {
                rArr[i] = gArr[i] = bArr[i] = 0.f;
                continue;
            }
            float rgb[3];
            m_map->LookupRGB(sArr[i], tArr[i], 0.f, rgb);
            // MIPMapGammaImpl: pow(raw, gamma) per component.
            rArr[i] = std::pow(ClampTexel(rgb[0]), m_gamma);
            gArr[i] = std::pow(ClampTexel(rgb[1]), m_gamma);
            bArr[i] = std::pow(ClampTexel(rgb[2]), m_gamma);
        }

        const RGBColorP mapRGB(enoki::load_unaligned<FloatP>(rArr),
                               enoki::load_unaligned<FloatP>(gArr),
                               enoki::load_unaligned<FloatP>(bArr));
        // Legacy multiplies the base color (tint) by the map spectrum.
        const RGBColorP rgb = m_tint * mapRGB;
        return RGBToSmitsSPD(rgb, sw, /*illuminant=*/true) * FloatP(m_gain);
    }

    SWCSpectrumP InfiniteLight::Le(const RayP &ray, MaskP active) const
    {
        // The escape ray travels toward the environment along ray.d.
        SpectrumWavelengthsP sw;
        sw.FromWavelength(ray.wavelengths);
        return EvalDir(ray.d, sw, active);
    }

    SWCSpectrumP InfiniteLight::Le(const DifferentialGeometryP &,
                                   const SpectrumWavelengthsP &sw,
                                   const Vector3fP &wo, MaskP active) const
    {
        // wo is the arrival direction (-ray.d).
        return EvalDir(-wo, sw, active);
    }

    MaskP InfiniteLight::Sample_Li(const SpectrumWavelengthsP &sw,
                                   const Point3fP &p, const Normal3fP &,
                                   const FloatP &u0, const FloatP &u1,
                                   const FloatP &, Point3fP *lightP,
                                   Vector3fP *wi, Normal3fP *lightN, FloatP *pdf,
                                   SWCSpectrumP *LeOut, MaskP,
                                   MaskP active) const
    {
        Vector3fP dir;
        if (!m_distrib)
        {
            // Uniform sphere: cosT = 1 - 2*u0 in [-1,1], phi = 2*pi*u1.
            const FloatP cosT = FloatP(1.f) - FloatP(2.f) * u0;
            const FloatP sinT = enoki::sqrt(
                enoki::max(FloatP(0.f), FloatP(1.f) - cosT * cosT));
            const FloatP phi = FloatP(2.f * PI) * u1;
            dir = Vector3fP(sinT * enoki::cos(phi), sinT * enoki::sin(phi),
                            cosT);
        }
        else
        {
            // Draw uv from the distribution, map to a direction in
            // environment space, rotate to world.
            alignas(64) float u0A[PACKET_WIDTH], u1A[PACKET_WIDTH];
            enoki::store_unaligned(u0A, u0);
            enoki::store_unaligned(u1A, u1);
            alignas(64) float sA[PACKET_WIDTH], tA[PACKET_WIDTH];
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
            {
                float uv[2];
                m_distrib->SampleContinuous(u0A[i], u1A[i], uv, nullptr);
                sA[i] = uv[0];
                tA[i] = enoki::clamp(uv[1], kPoleEps, 1.f - kPoleEps);
            }
            const Vector3fP wEnv = FromLatLong(
                enoki::load_unaligned<FloatP>(sA),
                enoki::load_unaligned<FloatP>(tA));
            dir = normalize(m_worldToLight.inverse() * wEnv);
        }

        enoki::masked(*wi, active) = dir;
        enoki::masked(*lightP, active) = p + dir * FloatP(KEnvGuard);
        // No meaningful surface normal for an env sphere.
        enoki::masked(*lightN, active) = Normal3fP(FloatP(0.f));
        // Solid angle density.
        enoki::masked(*pdf, active) = DirPdf(dir, active);

        enoki::masked(*LeOut, active) = EvalDir(dir, sw, active);

        // A uniform environment is valid in every direction.
        return active;
    }

    FloatP InfiniteLight::Pdf_L(const Point3fP &, const Normal3fP &,
                                const Point3fP &, const Normal3fP &, MaskP,
                                MaskP active) const
    {
        return enoki::select(active, FloatP(INV_FOURPI), FloatP(0.f));
    }

    FloatP InfiniteLight::Pdf_Escape(const Point3fP &, const Normal3fP &,
                                     const Vector3fP &wi, MaskP,
                                     MaskP active) const
    {
        // Direction aware density.
        return DirPdf(wi, active);
    }

    float InfiniteLight::Power() const
    {
        // Legacy SPDbase.Y() * pi * 4pi * R^2 * mapMean.
        return m_meanY * PI * 4.f * PI * m_worldRadius * m_worldRadius;
    }

    namespace
    {
        // Shared parse path for "infinite" and "infinitesample".
        std::shared_ptr<Light> CreateInfiniteImpl(const PluginContext &ctx,
                                                  bool buildDistrib)
        {
            const ParamSet &params = ctx.Params();

        // Emission tint.
        const RGBColor rgb = params.FindOneRGBColor("L", RGBColor(1.f));
        const RGBColorP tint(FloatP(rgb.r()), FloatP(rgb.g()), FloatP(rgb.b()));

        // Optional latlong HDR map. "mapname" is the legacy name; accept
        // "filename" as an alias.
        std::string mapname = params.FindOneString("mapname", "");
        if (mapname.empty())
            mapname = params.FindOneString("filename", "");

        // TODO: Mapping type latlong only. Warn and fall back for the others.
        const std::string mapping = params.FindOneString("mapping", "latlong");
        if (mapping != "latlong" && !mapping.empty())
            LOG(LUX_WARNING, LUX_SYSTEM)
                << "InfiniteLight: mapping '" << mapping
                << "' is unsupported; falling back to latlong.";

        const float gain = params.FindOneFloat("gain", 1.f);
        const float gamma = params.FindOneFloat("gamma", 1.f);

        std::shared_ptr<MIPMap> map;
        if (!mapname.empty())
        {
            map = GetCachedMIPMap(TexInfo{ImageFilterType::Bilinear, mapname,
                                          /*discardmm=*/0, 8.f,
                                          ImageWrap::Repeat});
            if (!map)
                LOG(LUX_WARNING, LUX_SYSTEM)
                    << "InfiniteLight: could not load env map '" << mapname
                    << "'; using constant tint.";
        }

        // worldToLight rotates world directions into the map's frame.
        const Transform worldToLight = ctx.transform.inverse();

        // Build the luminance importance grid before the map is moved away.
        std::shared_ptr<const Distribution2D> distrib;
        if (buildDistrib && map)
        {
            const int maxRes = params.FindOneInt("imapmaxresolution", 500);
            distrib = InfiniteLight::BuildDistribution(
                *map, gamma, uint32_t(std::max(2, maxRes)));
        }

        auto light =
            std::make_shared<InfiniteLight>(tint, std::move(map), gain, gamma,
                                            worldToLight, std::move(distrib));
        const float importance = params.FindOneFloat("importance", 1.f);
        light->SetImportance(importance);
            return light;
        }
    } // namespace

    std::shared_ptr<Light> InfiniteLight::CreateLight(const PluginContext &ctx)
    {
        return CreateInfiniteImpl(ctx, /*buildDistrib=*/false);
    }

    std::shared_ptr<Light>
    InfiniteLight::CreateImportanceSampled(const PluginContext &ctx)
    {
        return CreateInfiniteImpl(ctx, /*buildDistrib=*/true);
    }

    LUX2_REGISTER_LIGHT(InfiniteLight, "infinite");

    // Second registration pointing at the importance sampling factory.
    static ::lux2::DynamicLoader::RegisterLoader<
        ::lux2::DynamicLoader::CreateLight>
        __attribute__((used)) lux2RegInfiniteSample(
            ::lux2::DynamicLoader::registeredLights(), "infinitesample",
            &InfiniteLight::CreateImportanceSampled);

} // namespace lux2
