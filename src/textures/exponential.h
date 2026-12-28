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

#ifndef LUX2_TEXTURE_EXPONENTIAL_H
#define LUX2_TEXTURE_EXPONENTIAL_H

#include "core/texture.h"
#include "core/texture_mapping.h"

#include <memory>

namespace lux2
{
    class PluginContext;

    // Exponential decay along a mapped 3D direction
    // clamp(exp(-decay * (P - origin) . updir), 0, 1).
    class ExponentialTexture : public FloatTexture
    {
    public:
        ExponentialTexture(const Point3f &origin, const Vector3f &upDir,
                           float decay, const TextureMapping3D &map)
            : m_origin(origin), m_upDir(upDir), m_decay(decay), m_map(map)
        {
        }

        FloatP Evaluate(const DifferentialGeometryP &dg,
                        const SpectrumWavelengthsP &sw,
                        MaskP active = MaskP(true)) const override;

        // Legacy generic finite difference derivative.
        void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                    FloatP *dv) const override;

        // Legacy Y() == .5f.
        std::optional<float> IntegratedLuminance() const override
        {
            return .5f;
        }

        static std::shared_ptr<FloatTexture> CreateFloatTexture(
            const PluginContext &ctx);

    private:
        Point3f m_origin;
        Vector3f m_upDir;
        float m_decay;
        TextureMapping3D m_map;
    };

} // namespace lux2

#endif // LUX2_TEXTURE_EXPONENTIAL_H
