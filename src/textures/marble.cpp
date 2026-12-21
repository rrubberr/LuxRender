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

#include "textures/marble.h"

#include "core/color/color.h"
#include "core/noise.h"
#include "core/paramset.h"
#include "core/register.h"
#include "textures/noise_bump.h"

#include <enoki/array.h>

namespace lux2
{
    namespace
    {
        // The 9 point marble color spline (legacy marble.h). NC = 9, NSEG = 6.
        constexpr float kMarbleC[9][3] = {
            {.58f, .58f, .6f}, {.58f, .58f, .6f}, {.58f, .58f, .6f},
            {.5f, .5f, .5f},   {.6f, .59f, .58f}, {.58f, .58f, .6f},
            {.58f, .58f, .6f}, {.2f, .2f, .33f},  {.58f, .58f, .6f}};
        constexpr int kNC = 9;
        constexpr int kNSEG = kNC - 3;

        inline float LerpS(float t, float a, float b) { return a + t * (b - a); }
    } // namespace

    FloatP MarbleTexture::MarbleHeight(const DifferentialGeometryP &dg,
                                       MaskP active) const
    {
        Point3fP P = m_map.Map(dg, active);
        P = Point3fP{FloatP(m_scale) * P.x(), FloatP(m_scale) * P.y(),
                     FloatP(m_scale) * P.z()};
        const FloatP marble =
            P.y() + FloatP(m_variation) * noise::FBm(P, m_omega, m_octaves);
        return FloatP(.5f) + FloatP(.5f) * enoki::sin(marble);
    }

    SWCSpectrumP MarbleTexture::Evaluate(const DifferentialGeometryP &dg,
                                         const SpectrumWavelengthsP &sw,
                                         MaskP active) const
    {
        const FloatP t0 = MarbleHeight(dg, active);

        // Evaluate the Bezier spline per lane.
        alignas(64) float tArr[PACKET_WIDTH];
        enoki::store_unaligned(tArr, t0);

        alignas(64) float rArr[PACKET_WIDTH], gArr[PACKET_WIDTH],
            bArr[PACKET_WIDTH];
        for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            float t = tArr[i];
            int first = int(t * float(kNSEG));
            if (first < 0)
                first = 0;
            if (first > kNSEG - 1)
                first = kNSEG - 1;
            t = t * float(kNSEG) - float(first);

            const float *a = kMarbleC[first], *b = kMarbleC[first + 1],
                      *cc = kMarbleC[first + 2], *d = kMarbleC[first + 3];
            // de Casteljau cubic Bezier per channel.
            for (int ch = 0; ch < 3; ++ch)
            {
                const float s0 = LerpS(t, a[ch], b[ch]);
                const float s1 = LerpS(t, b[ch], cc[ch]);
                const float s2 = LerpS(t, cc[ch], d[ch]);
                const float u0 = LerpS(t, s0, s1);
                const float u1 = LerpS(t, s1, s2);
                const float v = 1.5f * LerpS(t, u0, u1);
                if (ch == 0)
                    rArr[i] = v;
                else if (ch == 1)
                    gArr[i] = v;
                else
                    bArr[i] = v;
            }
        }

        const RGBColorP rgb(enoki::load_unaligned<FloatP>(rArr),
                            enoki::load_unaligned<FloatP>(gArr),
                            enoki::load_unaligned<FloatP>(bArr));
        return RGBToSmitsSPD(rgb, sw, false);
    }

    void MarbleTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                               FloatP *dv) const
    {
        // Legacy bump height is EvalFloat == per-point Filter() (luminance) of
        // the evaluated spectrum.
        SpectrumWavelengthsP refSw;
        refSw.FromWavelength(FloatP(550.f));
        GenericBumpDuv(
            [&](const DifferentialGeometryP &d) {
                return SWCY(Evaluate(d, refSw), refSw);
            },
            dg, du, dv);
    }

    std::shared_ptr<ColorTexture> MarbleTexture::CreateColorTexture(
        const PluginContext &ctx)
    {
        const ParamSet &p = ctx.Params();
        return std::make_shared<MarbleTexture>(
            p.FindOneInt("octaves", 8), p.FindOneFloat("roughness", .5f),
            p.FindOneFloat("scale", 1.f), p.FindOneFloat("variation", .2f),
            TextureMapping3D::FromParams(ctx.transform, p, ctx.geomXforms));
    }

    LUX2_REGISTER_COLOR_TEXTURE(MarbleTexture, "marble");

} // namespace lux2
