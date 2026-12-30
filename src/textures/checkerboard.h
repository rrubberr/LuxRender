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

#ifndef LUX2_TEXTURE_CHECKERBOARD_H
#define LUX2_TEXTURE_CHECKERBOARD_H

#include "core/texture.h"
#include "core/texture_mapping.h"

#include <memory>

namespace lux2
{

class PluginContext;

// Shared state for the 2D/3D checkerboard including the mapping, the dimension,
// the two subtextures.
class CheckerboardCore
{
  public:
    CheckerboardCore(const TextureMapping2D &map2, const TextureMapping3D &map3,
                     bool is3D, std::shared_ptr<Texture<FloatP>> tex1,
                     std::shared_ptr<Texture<FloatP>> tex2)
        : map2_(map2), map3_(map3), is3D_(is3D), tex1_(std::move(tex1)),
          tex2_(std::move(tex2))
    {
    }

  protected:
    // True on lanes that land on tex1.
    MaskP FirstCheck(const DifferentialGeometryP &dg, MaskP active) const;

    // The mapping Jacobian contribution used by the bump edge term.
    void MapDuvJacobian(const DifferentialGeometryP &dg, FloatP *dsdu,
                        FloatP *dtdu, FloatP *dsdv, FloatP *dtdv) const;

    TextureMapping2D map2_;
    TextureMapping3D map3_;
    bool is3D_;
    std::shared_ptr<Texture<FloatP>> tex1_;
    std::shared_ptr<Texture<FloatP>> tex2_;
};

// Float checkerboard returns tex1/tex2 by parity.
class CheckerboardFloatTexture : public FloatTexture, public CheckerboardCore
{
  public:
    using CheckerboardCore::CheckerboardCore;

    FloatP Evaluate(const DifferentialGeometryP &dg,
                    const SpectrumWavelengthsP &sw,
                    MaskP active = MaskP(true)) const override;

    void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                FloatP *dv) const override;

    static std::shared_ptr<FloatTexture>
    CreateFloatTexture(const PluginContext &ctx);
};

// Color checkerboard returns tex1/tex2 (color textures) by parity.
class CheckerboardColorTexture : public ColorTexture, public CheckerboardCore
{
  public:
    using CheckerboardCore::CheckerboardCore;

    SWCSpectrumP Evaluate(const DifferentialGeometryP &dg,
                          const SpectrumWavelengthsP &sw,
                          MaskP active = MaskP(true)) const override;

    void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                FloatP *dv) const override;

    static std::shared_ptr<ColorTexture>
    CreateColorTexture(const PluginContext &ctx);
};

} // namespace lux2

#endif // LUX2_TEXTURE_CHECKERBOARD_H
