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

#ifndef LUX2_TEXTURE_COLORDEPTH_H
#define LUX2_TEXTURE_COLORDEPTH_H

#include "core/texture.h"

#include <algorithm>
#include <memory>

namespace lux2
{
    class PluginContext;

    // Optical density transform Ln(clamp(Kt, 1e-9, 1)) / d with
    // d = -max(1e-3, depth).
    class ColorDepthTexture : public ColorTexture
    {
    public:
        ColorDepthTexture(float depth, std::shared_ptr<ColorTexture> color)
            : m_d(-std::max(1e-3f, depth)), m_color(std::move(color))
        {
        }

        SWCSpectrumP Evaluate(const DifferentialGeometryP &dg,
                              const SpectrumWavelengthsP &sw,
                              MaskP active = MaskP(true)) const override;

        bool IsConstant() const override { return m_color->IsConstant(); }

        static std::shared_ptr<ColorTexture> CreateColorTexture(
            const PluginContext &ctx);

    private:
        float m_d;
        std::shared_ptr<ColorTexture> m_color;
    };

} // namespace lux2

#endif // LUX2_TEXTURE_COLORDEPTH_H
