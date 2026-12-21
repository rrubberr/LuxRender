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

#include "textures/band.h"

#include "core/register.h"
#include "textures/combiner_util.h"

#include <enoki/array.h>
#include <algorithm>

namespace lux2
{
    Int32P BandTexture::SegmentIndex(const FloatP &a) const
    {
        // raw p = number of offsets <= a.
        const int n = int(m_offsets.size());
        const float *off = m_offsets.data();
        const Int32P p = enoki::binary_search(
            0, n, [&](const Int32P &mid) -> MaskP
            { return enoki::gather<FloatP>(off, mid) <= a; });
        // Clamp to [1, n-1].
        return clamp(p, Int32P(1), Int32P(n - 1));
    }

    FloatP BandTexture::Evaluate(const DifferentialGeometryP &dg,
                                 const SpectrumWavelengthsP &sw,
                                 MaskP active) const
    {
        const int n = int(m_tex.size());
        if (n == 0)
            return FloatP(0.f);
        if (n == 1)
            return m_tex[0]->Evaluate(dg, sw, active);

        const FloatP a = m_amount->Evaluate(dg, sw, active);
        const Int32P p = SegmentIndex(a);

        // Select the per lane pair by segment.
        std::vector<FloatP> vals;
        vals.resize(size_t(n));
        for (int i = 0; i < n; ++i)
            vals[size_t(i)] = m_tex[size_t(i)]->Evaluate(dg, sw, active);

        FloatP result(0.f);
        for (int i = 1; i < n; ++i)
        {
            const MaskP seg = eq(p, Int32P(i));
            const FloatP denom = FloatP(m_offsets[i] - m_offsets[i - 1]);
            FloatP t = (a - FloatP(m_offsets[i - 1])) / max(denom, FloatP(EPS_DENOM));
            t = clamp(t, FloatP(0.f), FloatP(1.f));
            const FloatP blended =
                enoki::lerp(vals[size_t(i - 1)], vals[size_t(i)], t);
            result = select(seg, blended, result);
        }
        return result;
    }

    void BandTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                             FloatP *dv) const
    {
        const int n = int(m_tex.size());
        if (n == 0)
        {
            *du = FloatP(0.f);
            *dv = FloatP(0.f);
            return;
        }
        if (n == 1)
        {
            m_tex[0]->GetDuv(dg, du, dv);
            return;
        }

        const FloatP a = m_amount->Evaluate(dg, SpectrumWavelengthsP());
        const Int32P p = SegmentIndex(a);

        FloatP dua, dva;
        m_amount->GetDuv(dg, &dua, &dva);

        // Per texture gradients and reference wavelength values.
        std::vector<FloatP> duT, dvT, valT;
        duT.resize(size_t(n));
        dvT.resize(size_t(n));
        valT.resize(size_t(n));
        SpectrumWavelengthsP refSw;
        refSw.FromWavelength(FloatP(550.f));
        for (int i = 0; i < n; ++i)
        {
            m_tex[size_t(i)]->GetDuv(dg, &duT[size_t(i)], &dvT[size_t(i)]);
            valT[size_t(i)] = m_tex[size_t(i)]->Evaluate(dg, refSw);
        }

        FloatP duOut(0.f), dvOut(0.f);
        for (int i = 1; i < n; ++i)
        {
            const MaskP seg = eq(p, Int32P(i));
            const FloatP denom = FloatP(m_offsets[i] - m_offsets[i - 1]);
            FloatP t = (a - FloatP(m_offsets[i - 1])) / max(denom, FloatP(EPS_DENOM));
            t = clamp(t, FloatP(0.f), FloatP(1.f));

            const FloatP d = valT[size_t(i)] - valT[size_t(i - 1)];
            // Lerp(a, du1, du2) + d * dua, with a broadcast as the lerp weight.
            const FloatP duB = enoki::lerp(duT[size_t(i - 1)], duT[size_t(i)], a) +
                               d * dua;
            const FloatP dvB = enoki::lerp(dvT[size_t(i - 1)], dvT[size_t(i)], a) +
                               d * dva;
            duOut = select(seg, duB, duOut);
            dvOut = select(seg, dvB, dvOut);
        }
        *du = duOut;
        *dv = dvOut;
    }

    std::shared_ptr<FloatTexture> BandTexture::CreateFloatTexture(
        const PluginContext &ctx)
    {
        std::uint32_t n = 0;
        const float *o = ctx.Params().FindFloat("offsets", &n);
        if (!o || n == 0)
            return std::make_shared<ConstantTexture<FloatP>>(FloatP(0.f));
        std::vector<float> offsets(o, o + n);
        for (std::uint32_t i = 0; i + 1 < n; ++i)
            if (offsets[i] > offsets[i + 1])
                LOG(LUX_ERROR, LUX_LIMIT)
                    << "Offsets in 'band' texture are not in ascending order";
        auto tex = combiner::resolveTextures(ctx, n, /*color=*/false, 0.f,
                                             RGBColor(0.f));
        auto amount = combiner::resolveFloat(ctx, "amount", .5f);
        return std::make_shared<BandTexture>(std::move(offsets), std::move(tex),
                                             std::move(amount));
    }

    std::shared_ptr<ColorTexture> BandTexture::CreateColorTexture(
        const PluginContext &ctx)
    {
        std::uint32_t n = 0;
        const float *o = ctx.Params().FindFloat("offsets", &n);
        if (!o || n == 0)
            return std::make_shared<ConstantColorTexture>(RGBColorP(
                FloatP(0.f), FloatP(0.f), FloatP(0.f)));
        std::vector<float> offsets(o, o + n);
        for (std::uint32_t i = 0; i + 1 < n; ++i)
            if (offsets[i] > offsets[i + 1])
                LOG(LUX_ERROR, LUX_LIMIT)
                    << "Offsets in 'band' texture are not in ascending order";
        auto tex = combiner::resolveTextures(ctx, n, /*color=*/true, 0.f,
                                             RGBColor(0.f));
        auto amount = combiner::resolveFloat(ctx, "amount", .5f);
        return std::make_shared<BandTexture>(std::move(offsets), std::move(tex),
                                             std::move(amount));
    }

    LUX2_REGISTER_FLOAT_TEXTURE(BandTexture, "band");
    LUX2_REGISTER_COLOR_TEXTURE(BandTexture, "band");

} // namespace lux2
