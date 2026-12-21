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

#ifndef LUX2_TEXTURE_CAUCHYTEXTURE_H
#define LUX2_TEXTURE_CAUCHYTEXTURE_H

#include "core/texture.h"

#include <memory>

namespace lux2
{

    class PluginContext;

    // A dispersive dielectric IOR following the Cauchy formula
    // eta(lambda) = cauchya + cauchyb * 1e6 / lambda^2 (in nm).
    class CauchyTexture : public FresnelTexture
    {
    public:
        CauchyTexture(float cauchya, float cauchyb)
            : m_cauchya(cauchya), m_cb(cauchyb * 1e6f)
        {
        }

        FresnelGeneralP Evaluate(const DifferentialGeometryP &dg,
                                 const SpectrumWavelengthsP &sw,
                                 MaskP active = MaskP(true)) const override;

        bool IsConstant() const override { return true; }

        static std::shared_ptr<FresnelTexture> CreateFresnelTexture(
            const PluginContext &ctx);

    private:
        float m_cauchya; // constant term of the IOR
        float m_cb;      // cauchyb scaled by 1e6
    };

    // Converts Abbe number / refractive index into Cauchy coefficients
    // and returns a CauchyTexture.
    class AbbeTexture
    {
    public:
        static std::shared_ptr<FresnelTexture> CreateFresnelTexture(
            const PluginContext &ctx);
    };

} // namespace lux2

#endif // LUX2_TEXTURE_CAUCHYTEXTURE_H
