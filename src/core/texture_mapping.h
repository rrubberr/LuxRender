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
 *   This project is based on PBRT; see <http://www/pbrt.org>              *
 ***************************************************************************/

#ifndef LUX2_TEXTURE_MAPPING_H
#define LUX2_TEXTURE_MAPPING_H

#include "core/bsdf.h"
#include "core/math/geometry.h"
#include "core/math/transform.h"
#include "core/math/vecp.h"

#include <cstdint>

namespace lux2
{
class ParamSet;
class GeomXformTable;

// -----------------------------------------------------------------------
// 2D mapping
// -----------------------------------------------------------------------

// Mapping kinds uv, spherical, cylindrical, planar.
enum class Map2DKind : std::uint8_t
{
    UV,
    Spherical,
    Cylindrical,
    Planar
};

// Value type 2D texture mapping.
class TextureMapping2D
{
  public:
    // Build from the mapping/uscale/vscale/udelta/vdelta/v1/
    // v2 parameters.
    static TextureMapping2D FromParams(const Transform &tex2world,
                                       const ParamSet &tp);

    // UV only s = su*u + du, t = sv*v + dv.
    static TextureMapping2D
    UV(float su = 1.f, float sv = 1.f, float du = 0.f, float dv = 0.f)
    {
        TextureMapping2D m;
        m.kind_ = Map2DKind::UV;
        m.su_ = su;
        m.sv_ = sv;
        m.du_ = du;
        m.dv_ = dv;
        return m;
    }

    Map2DKind
    Kind() const
    {
        return kind_;
    }

    // Mapped coordinates at a shading packet.
    void Map(const DifferentialGeometryP &dg, FloatP *s, FloatP *t) const;

    // Mapped coordinates plus the 2x2 Jacobian d(s,t)/d(u,v) for bump
    // mapping (legacy MapDuv).
    void MapDuv(const DifferentialGeometryP &dg, FloatP *s, FloatP *t,
                FloatP *dsdu, FloatP *dtdu, FloatP *dsdv, FloatP *dtdv) const;

  private:
    TextureMapping2D() = default;

    Map2DKind kind_ = Map2DKind::UV;
    // uv/spherical/cylindrical scale/delta.
    float su_ = 1.f, sv_ = 1.f, du_ = 0.f, dv_ = 0.f;
    // spherical/cylindrical WorldToTexture (legacy Inverse(tex2world)).
    Transform worldToTexture_;
    // planar two projection vectors.
    Vector3f vs_ = Vector3f(1.f, 0.f, 0.f);
    Vector3f vt_ = Vector3f(0.f, 1.f, 0.f);
};

// -----------------------------------------------------------------------
// 3D mapping
// -----------------------------------------------------------------------

// Coordinate kinds from the "coordinates" parameter.
enum class Map3DKind : std::uint8_t
{
    Global,
    Local,
    UV,
    GlobalNormal,
    LocalNormal
};

// Value type 3D texture mapping.
class TextureMapping3D
{
  public:
    // Build from the "coordinates" parameter plus the per-texture
    // "scale"/"rotate"/"translate" options.
    static TextureMapping3D FromParams(const Transform &tex2world,
                                       const ParamSet &tp,
                                       const GeomXformTable *table = nullptr);

    static TextureMapping3D
    Global(const Transform &texXform)
    {
        TextureMapping3D m;
        m.kind_ = Map3DKind::Global;
        m.texXform_ = texXform;
        return m;
    }

    Map3DKind
    Kind() const
    {
        return kind_;
    }

    // Mapped point at a shading packet. `active` is forwarded to the Local
    // path for table lookup.
    Point3fP Map(const DifferentialGeometryP &dg,
                 MaskP active = MaskP(true)) const;

    // The world->texture transform used by Map().
    const Transform *
    WorldToTextureOrNull() const
    {
        switch (kind_)
            {
            case Map3DKind::Global:
                return &texXform_;
            case Map3DKind::Local:
                return table_ ? &texXform_ : nullptr;
            default:
                return nullptr;
            }
    }

    // TODO: There is deliberately NO 3D MapDuv.

  private:
    TextureMapping3D() = default;

    Map3DKind kind_ = Map3DKind::Global;
    // tex2world
    Transform texXform_;
    const GeomXformTable *table_ = nullptr;
};

} // namespace lux2

#endif // LUX2_TEXTURE_MAPPING_H