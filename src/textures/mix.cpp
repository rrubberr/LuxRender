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

#include "textures/mix.h"

#include "core/register.h"
#include "textures/combiner_util.h"

namespace lux2
{
    FloatP MixTexture::Evaluate(const DifferentialGeometryP &dg,
                                const SpectrumWavelengthsP &sw,
                                MaskP active) const
    {
        const FloatP t1 = m_t1->Evaluate(dg, sw, active);
        const FloatP t2 = m_t2->Evaluate(dg, sw, active);
        const FloatP amt = m_amount->Evaluate(dg, sw, active);
        // Lerp(amt, t1, t2) = t1 + amt * (t2 - t1)
        return t1 + amt * (t2 - t1);
    }

    void MixTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                            FloatP *dv) const
    {
        FloatP dua, dva, du1, dv1, du2, dv2;
        m_amount->GetDuv(dg, &dua, &dva);
        m_t1->GetDuv(dg, &du1, &dv1);
        m_t2->GetDuv(dg, &du2, &dv2);
        const FloatP a = m_amount->Evaluate(dg, SpectrumWavelengthsP());

        // Legacy d = tex2->EvalFloat - tex1->EvalFloat.
        SpectrumWavelengthsP refSw;
        refSw.FromWavelength(FloatP(550.f));
        const FloatP d = m_t2->Evaluate(dg, refSw) - m_t1->Evaluate(dg, refSw);

        // Lerp(a, du1, du2) + d * dua.
        *du = du1 + a * (du2 - du1) + d * dua;
        *dv = dv1 + a * (dv2 - dv1) + d * dva;
    }

    std::shared_ptr<FloatTexture> MixTexture::CreateFloatTexture(
        const PluginContext &ctx)
    {
        return std::make_shared<MixTexture>(
            combiner::resolveFloat(ctx, "tex1", 0.f),
            combiner::resolveFloat(ctx, "tex2", 1.f),
            combiner::resolveFloat(ctx, "amount", .5f));
    }

    std::shared_ptr<ColorTexture> MixTexture::CreateColorTexture(
        const PluginContext &ctx)
    {
        return std::make_shared<MixTexture>(
            combiner::resolveColor(ctx, "tex1", RGBColor(0.f)),
            combiner::resolveColor(ctx, "tex2", RGBColor(1.f)),
            combiner::resolveFloat(ctx, "amount", .5f));
    }

    LUX2_REGISTER_FLOAT_TEXTURE(MixTexture, "mix");
    LUX2_REGISTER_COLOR_TEXTURE(MixTexture, "mix");

} // namespace lux2
