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

#ifndef LUX2_TEXTURES_BLENDER_BASE_H
#define LUX2_TEXTURES_BLENDER_BASE_H

#include "core/dynload.h"
#include "core/material_util.h"
#include "core/paramset.h"
#include "core/texture.h"
#include "core/texture_mapping.h"
#include "textures/blender_texlib.h"

#include <memory>
#include <string>

namespace lux2
{

// Shared base of the ten "blender_*" float textures.
class BlenderTexture3D : public FloatTexture
{
  public:
    BlenderTexture3D(const blender::Tex &tex, const TextureMapping3D &map,
                     std::shared_ptr<Texture<FloatP>> tex1,
                     std::shared_ptr<Texture<FloatP>> tex2)
        : tex_(tex), map_(map), tex1_(std::move(tex1)), tex2_(std::move(tex2))
    {
    }

    FloatP Evaluate(const DifferentialGeometryP &dg,
                    const SpectrumWavelengthsP &sw,
                    MaskP active = MaskP(true)) const override;

    void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                FloatP *dv) const override;

  protected:
    // A Tex with the type and the parameters common to all ten.
    static blender::Tex InitTex(const PluginContext &ctx, blender::TexType type);

    // Build a wrapper with its mapping and tex1/tex2.
    template <typename T>
    static std::shared_ptr<FloatTexture>
    Make(const PluginContext &ctx, const blender::Tex &tex)
    {
        return std::make_shared<T>(
            tex,
            TextureMapping3D::FromParams(ctx.transform, ctx.Params(),
                                         ctx.geomXforms),
            getFloatTex(ctx, "tex1", 0.f), getFloatTex(ctx, "tex2", 1.f));
    }

    // Scene token -> enum. Unknown tokens log an error and give the default.
    static int GetBlendType(const std::string &name);
    static int GetCloudType(const std::string &name);
    static int GetMarbleType(const std::string &name);
    static int GetMusgraveType(const std::string &name);
    static int GetStucciType(const std::string &name);
    static int GetVoronoiType(const std::string &name);
    static int GetWoodType(const std::string &name);
    static int GetNoiseType(const std::string &name);
    static int GetNoiseBasis(const std::string &name);
    static int GetNoiseShape(const std::string &name);

  private:
    // Legacy GetF over the active lanes. Other lanes return 0.
    FloatP GetF(const Point3fP &p, MaskP active) const;

    blender::Tex tex_;
    TextureMapping3D map_;
    std::shared_ptr<Texture<FloatP>> tex1_;
    std::shared_ptr<Texture<FloatP>> tex2_;
};

} // namespace lux2

#endif // LUX2_TEXTURES_BLENDER_BASE_H
