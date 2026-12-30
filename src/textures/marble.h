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

#ifndef LUX2_TEXTURE_MARBLE_H
#define LUX2_TEXTURE_MARBLE_H

#include "core/texture.h"
#include "core/texture_mapping.h"

namespace lux2
{
class PluginContext;

// Marble texture is sin(scaled-y + variation*FBm) for a 9 point Bezier
// color spline.
class MarbleTexture : public ColorTexture
{
  public:
    MarbleTexture(int octaves, float omega, float scale, float variation,
                  const TextureMapping3D &map)
        : octaves_(octaves), omega_(omega), scale_(scale),
          variation_(variation), map_(map)
    {
    }

    SWCSpectrumP Evaluate(const DifferentialGeometryP &dg,
                          const SpectrumWavelengthsP &sw,
                          MaskP active = MaskP(true)) const override;

    void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                FloatP *dv) const override;

    static std::shared_ptr<ColorTexture>
    CreateColorTexture(const PluginContext &ctx);

  private:
    // The scalar marble height (legacy EvalFloat): t in [0,1] from the
    // sine of the turbulence displaced y coordinate.
    FloatP MarbleHeight(const DifferentialGeometryP &dg, MaskP active) const;

    int octaves_;
    float omega_;
    float scale_;
    float variation_;
    TextureMapping3D map_;
};

} // namespace lux2

#endif // LUX2_TEXTURE_MARBLE_H
