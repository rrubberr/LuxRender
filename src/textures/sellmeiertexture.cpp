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

#include "textures/sellmeiertexture.h"

#include "core/dynload.h"
#include "core/error.h"
#include "core/math/math.h"
#include "core/paramset.h"
#include "core/register.h"

namespace lux2
{

    FresnelGeneralP SellmeierTexture::Evaluate(const DifferentialGeometryP &,
                                               const SpectrumWavelengthsP &sw,
                                               MaskP) const
    {
        // Legacy ior2 = A + sum_i B_i * w^2 / (w^2 - C_i), eta = sqrt(ior2).
        const FloatP w = sw.w;
        const FloatP w2 = w * w;
        FloatP ior2(m_a);
        for (std::size_t i = 0; i < m_b.size(); ++i)
        {
            // Keep the sign of the denominator, floor its magnitude.
            const FloatP den = w2 - FloatP(m_c[i]);
            const FloatP safeDen =
                select(den >= FloatP(0.f), max(den, FloatP(EPS_DENOM)),
                       min(den, FloatP(-EPS_DENOM)));
            ior2 += FloatP(m_b[i]) * w2 / safeDen;
        }

        FresnelGeneralP f;
        // Clamp before sqrt.
        f.eta = sqrt(max(ior2, FloatP(0.f)));
        f.k = FloatP(0.f);
        f.model = FresnelModel::Dielectric;
        return f;
    }

    std::shared_ptr<FresnelTexture> SellmeierTexture::CreateFresnelTexture(
        const PluginContext &ctx)
    {
        const ParamSet &params = ctx.Params();
        const float a = params.FindOneFloat("A", 1.f);
        std::uint32_t nb = 0, nc = 0;
        const float *b = params.FindFloat("B", &nb);
        const float *c = params.FindFloat("C", &nc);
        if (nb != nc)
        {
            LOG(LUX_ERROR, LUX_CONSISTENCY)
                << "Number of Sellmeier parameters inconsistent (" << nb
                << " B vs " << nc << " C)";
            // Fall back so the pipeline still gets a valid IOR.
            const std::uint32_t n = nb < nc ? nb : nc;
            return std::make_shared<SellmeierTexture>(a, b, c, n);
        }
        return std::make_shared<SellmeierTexture>(a, b, c, nb);
    }

    LUX2_REGISTER_FRESNEL_TEXTURE(SellmeierTexture, "sellmeier");

} // namespace lux2
