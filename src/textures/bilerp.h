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

#ifndef LUX2_TEXTURE_BILERP_H
#define LUX2_TEXTURE_BILERP_H

#include "core/texture.h"
#include "core/texture_mapping.h"

namespace lux2
{

    class PluginContext;

    // Bilinear interpolation of four constant corner values.

    // TODO: legacy also registers a fresnel variant!

    class BilerpFloatTexture : public FloatTexture
    {
    public:
        BilerpFloatTexture(const TextureMapping2D &map, float v00, float v01,
                           float v10, float v11)
            : m_map(map), m_v00(v00), m_v01(v01), m_v10(v10), m_v11(v11)
        {
        }

        FloatP Evaluate(const DifferentialGeometryP &dg,
                        const SpectrumWavelengthsP &sw,
                        MaskP active = MaskP(true)) const override;

        // Analytic height gradient through the MapDuv Jacobian
        void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                    FloatP *dv) const override;

        // Bilinear values stay inside the corner hull.
        std::optional<ValueRange> Range() const override;

        static std::shared_ptr<FloatTexture> CreateFloatTexture(const PluginContext &ctx);

    private:
        TextureMapping2D m_map;
        float m_v00, m_v01, m_v10, m_v11;
    };

    // Color bilerp over v00/v01/v10/v11 RGB parameters.
    class BilerpColorTexture : public ColorTexture
    {
    public:
        BilerpColorTexture(const TextureMapping2D &map, const RGBColorP &v00,
                           const RGBColorP &v01, const RGBColorP &v10,
                           const RGBColorP &v11)
            : m_map(map), m_v00(v00), m_v01(v01), m_v10(v10), m_v11(v11),
              m_isIlluminant(false)
        {
        }

        SWCSpectrumP Evaluate(const DifferentialGeometryP &dg,
                              const SpectrumWavelengthsP &sw,
                              MaskP active = MaskP(true)) const override;

        // Analytic gradient of the channel mean height.
        void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                    FloatP *dv) const override;

        // Switch the white reference to the illuminant (D65) basis.
        void SetIlluminant() { m_isIlluminant = true; }

        static std::shared_ptr<ColorTexture> CreateColorTexture(const PluginContext &ctx);

    private:
        TextureMapping2D m_map;
        RGBColorP m_v00, m_v01, m_v10, m_v11;
        bool m_isIlluminant;
    };

} // namespace lux2

#endif // LUX2_TEXTURE_BILERP_H
