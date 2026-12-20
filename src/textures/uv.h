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

#ifndef LUX2_TEXTURE_UV_H
#define LUX2_TEXTURE_UV_H

#include "core/texture.h"
#include "core/texture_mapping.h"

namespace lux2
{

    class PluginContext;

    // The UV debug texture maps the fractional (s,t) coordinates of the 2D
    // mapping into red/green.
    class UVTexture : public ColorTexture
    {
    public:
        explicit UVTexture(const TextureMapping2D &map) : m_map(map) {}

        SWCSpectrumP Evaluate(const DifferentialGeometryP &dg,
                              const SpectrumWavelengthsP &sw,
                              MaskP active = MaskP(true)) const override;

        // Legacy du = dsdu + dtdu, dv = dsdv + dtdv (the fract() derivative
        // is 1 almost everywhere).
        void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                    FloatP *dv) const override;

        static std::shared_ptr<ColorTexture> CreateColorTexture(const PluginContext &ctx);

    private:
        TextureMapping2D m_map;
    };

} // namespace lux2

#endif // LUX2_TEXTURE_UV_H
