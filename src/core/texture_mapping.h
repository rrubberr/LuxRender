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
        static TextureMapping2D UV(float su = 1.f, float sv = 1.f,
                                   float du = 0.f, float dv = 0.f)
        {
            TextureMapping2D m;
            m.m_kind = Map2DKind::UV;
            m.m_su = su; m.m_sv = sv; m.m_du = du; m.m_dv = dv;
            return m;
        }

        Map2DKind Kind() const { return m_kind; }

        // Mapped coordinates at a shading packet.
        void Map(const DifferentialGeometryP &dg, FloatP *s, FloatP *t) const;

        // Mapped coordinates plus the 2x2 Jacobian d(s,t)/d(u,v) for bump
        // mapping (legacy MapDuv).
        void MapDuv(const DifferentialGeometryP &dg, FloatP *s, FloatP *t,
                    FloatP *dsdu, FloatP *dtdu, FloatP *dsdv,
                    FloatP *dtdv) const;

    private:
        TextureMapping2D() = default;

        Map2DKind m_kind = Map2DKind::UV;
        // uv/spherical/cylindrical scale/delta.
        float m_su = 1.f, m_sv = 1.f, m_du = 0.f, m_dv = 0.f;
        // spherical/cylindrical WorldToTexture (legacy Inverse(tex2world)).
        Transform m_worldToTexture;
        // planar two projection vectors.
        Vector3f m_vs = Vector3f(1.f, 0.f, 0.f);
        Vector3f m_vt = Vector3f(0.f, 1.f, 0.f);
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

        static TextureMapping3D Global(const Transform &texXform)
        {
            TextureMapping3D m;
            m.m_kind = Map3DKind::Global;
            m.m_texXform = texXform;
            return m;
        }

        Map3DKind Kind() const { return m_kind; }

        // Mapped point at a shading packet. `active` is forwarded to the Local
        // path for table lookup.
        Point3fP Map(const DifferentialGeometryP &dg,
                     MaskP active = MaskP(true)) const;

        // The world->texture transform used by Map().
        const Transform *WorldToTextureOrNull() const
        {
            switch (m_kind)
            {
            case Map3DKind::Global:
                return &m_texXform;
            case Map3DKind::Local:
                return m_table ? &m_texXform : nullptr;
            default:
                return nullptr;
            }
        }

        // TODO: There is deliberately NO 3D MapDuv.

    private:
        TextureMapping3D() = default;

        Map3DKind m_kind = Map3DKind::Global;
        // tex2world
        Transform m_texXform;
        const GeomXformTable *m_table = nullptr;
    };

} // namespace lux2

#endif // LUX2_TEXTURE_MAPPING_H