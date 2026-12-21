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

#include "textures/cauchytexture.h"

#include "core/color/color.h"
#include "core/dynload.h"
#include "core/paramset.h"
#include "core/register.h"

namespace lux2
{

    FresnelGeneralP CauchyTexture::Evaluate(const DifferentialGeometryP &,
                                            const SpectrumWavelengthsP &sw,
                                            MaskP) const
    {
        // Legacy FresnelCauchy::ComplexEvaluate with SigmaA == 0
        // eta(w) = cauchya + (cauchyb * 1e6) / w^2,  k(w) = 0.
        const FloatP w = sw.w;
        FresnelGeneralP f;
        f.eta = FloatP(m_cauchya) + FloatP(m_cb) / (w * w);
        f.k = FloatP(0.f);
        // Legacy uses DIELECTRIC_FRESNEL explicitly.
        f.model = FresnelModel::Dielectric;
        return f;
    }

    std::shared_ptr<FresnelTexture> CauchyTexture::CreateFresnelTexture(
        const PluginContext &ctx)
    {
        const ParamSet &params = ctx.Params();
        const float cauchyb = params.FindOneFloat("cauchyb", 0.f);
        const float index = params.FindOneFloat("index", -1.f);
        float cauchya;
        if (index > 0.f)
            cauchya = params.FindOneFloat(
                "cauchya",
                index - cauchyb * 1e6f / (WAVELENGTH_END * WAVELENGTH_START));
        else
            cauchya = params.FindOneFloat("cauchya", 1.5f);
        return std::make_shared<CauchyTexture>(cauchya, cauchyb);
    }

    std::shared_ptr<FresnelTexture> AbbeTexture::CreateFresnelTexture(
        const PluginContext &ctx)
    {
        const ParamSet &params = ctx.Params();

        // Which Fraunhofer lines to use (default, D, e or custom).
        const std::string type = params.FindOneString("type", "d");

        float lambda_D = 587.5618f;
        float lambda_F = 486.13f;
        float lambda_C = 656.28f;
        if (type == "D")
        {
            lambda_D = 589.29f;
        }
        else if (type == "e")
        {
            lambda_D = 546.07f;
            lambda_F = 479.99f;
            lambda_C = 643.85f;
        }
        else if (type == "custom")
        {
            lambda_D = params.FindOneFloat("lambda_D", lambda_D);
            lambda_F = params.FindOneFloat("lambda_F", lambda_F);
            lambda_C = params.FindOneFloat("lambda_C", lambda_C);
        }

        // Defaults are the d-line values for BK7.
        const float V = params.FindOneFloat("V", 64.17f);
        const float n = params.FindOneFloat("n", 1.51680f);

        // Convert wavelengths from nm to um and square them.
        lambda_D *= 1e-3f;
        lambda_F *= 1e-3f;
        lambda_C *= 1e-3f;
        lambda_D *= lambda_D;
        lambda_F *= lambda_F;
        lambda_C *= lambda_C;

        const float cauchy_B =
            (n - 1.f) * (lambda_C * lambda_F) / (V * (lambda_C - lambda_F));
        const float cauchy_A = n - cauchy_B / lambda_D;

        return std::make_shared<CauchyTexture>(cauchy_A, cauchy_B);
    }

    LUX2_REGISTER_FRESNEL_TEXTURE(CauchyTexture, "cauchy");
    LUX2_REGISTER_FRESNEL_TEXTURE(AbbeTexture, "abbe");

} // namespace lux2
