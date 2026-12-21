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

#ifndef LUX2_TEXTURE_SELLMEIERTEXTURE_H
#define LUX2_TEXTURE_SELLMEIERTEXTURE_H

#include "core/texture.h"

#include <memory>
#include <vector>

namespace lux2
{

    class PluginContext;

    // Sellmeier dispersion formula for a wavelength dependent dielectric IOR
    // is eta^2(lambda) = A + sum_i B_i * lambda^2 / (lambda^2 - C_i).
    class SellmeierTexture : public FresnelTexture
    {
    public:
        SellmeierTexture(float a, const float *b, const float *c, std::size_t n)
            : m_a(a), m_b(b, b + n), m_c(c, c + n)
        {
            // Legacy "Sellmeier expects wavelength in um but we have it in nm".
            for (float &ci : m_c)
                ci *= 1e6f;
        }

        FresnelGeneralP Evaluate(const DifferentialGeometryP &dg,
                                 const SpectrumWavelengthsP &sw,
                                 MaskP active = MaskP(true)) const override;

        bool IsConstant() const override { return true; }

        static std::shared_ptr<FresnelTexture> CreateFresnelTexture(
            const PluginContext &ctx);

    private:
        float m_a;
        std::vector<float> m_b;
        std::vector<float> m_c; // stored in nm^2
    };

} // namespace lux2

#endif // LUX2_TEXTURE_SELLMEIERTEXTURE_H
