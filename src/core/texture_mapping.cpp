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

#include "core/texture_mapping.h"

#include "core/error.h"
#include "core/geom_xform.h"
#include "core/math/math.h"
#include "core/paramset.h"

#include <enoki/array.h>

namespace lux2
{
    namespace
    {
        // Azimuth in RADIANS, [0, 2pi).
        inline FloatP PhiRadians(const FloatP &x, const FloatP &y)
        {
            const FloatP p = enoki::atan2(y, x);
            return select(p < FloatP(0.f), p + FloatP(TWOPI), p);
        }
    } // namespace

    // -----------------------------------------------------------------------
    // 2D
    // -----------------------------------------------------------------------

    TextureMapping2D TextureMapping2D::FromParams(const Transform &tex2world,
                                                  const ParamSet &tp)
    {
        const std::string type = tp.FindOneString("mapping", "uv");
        TextureMapping2D m;
        if (type == "uv")
        {
            m.m_kind = Map2DKind::UV;
            m.m_su = tp.FindOneFloat("uscale", 1.f);
            m.m_sv = tp.FindOneFloat("vscale", 1.f);
            m.m_du = tp.FindOneFloat("udelta", 0.f);
            m.m_dv = tp.FindOneFloat("vdelta", 0.f);
        }
        else if (type == "spherical")
        {
            m.m_kind = Map2DKind::Spherical;
            m.m_su = tp.FindOneFloat("uscale", 1.f);
            m.m_sv = tp.FindOneFloat("vscale", 1.f);
            m.m_du = tp.FindOneFloat("udelta", 0.f);
            m.m_dv = tp.FindOneFloat("vdelta", 0.f);
            m.m_worldToTexture = tex2world.inverse();
        }
        else if (type == "cylindrical")
        {
            m.m_kind = Map2DKind::Cylindrical;
            m.m_su = tp.FindOneFloat("uscale", 1.f);
            m.m_du = tp.FindOneFloat("udelta", 0.f);
            m.m_worldToTexture = tex2world.inverse();
        }
        else if (type == "planar")
        {
            m.m_kind = Map2DKind::Planar;
            m.m_vs = tp.FindOneVector("v1", Vector3f(1.f, 0.f, 0.f));
            m.m_vt = tp.FindOneVector("v2", Vector3f(0.f, 1.f, 0.f));
            m.m_du = tp.FindOneFloat("udelta", 0.f);
            m.m_dv = tp.FindOneFloat("vdelta", 0.f);
        }
        else
        {
            LOG(LUX_ERROR, LUX_UNIMPLEMENT)
                << "2D texture mapping '" << type << "' unknown";
            m.m_kind = Map2DKind::UV;
        }
        return m;
    }

    void TextureMapping2D::Map(const DifferentialGeometryP &dg, FloatP *s,
                               FloatP *t) const
    {
        switch (m_kind)
        {
        case Map2DKind::UV:
            *s = dg.uv_u * FloatP(m_su) + FloatP(m_du);
            *t = dg.uv_v * FloatP(m_sv) + FloatP(m_dv);
            return;
        case Map2DKind::Spherical:
        {
            // tex2world is always affine.
            const Vector3fP q(m_worldToTexture.transform_affine(dg.p));
            const FloatP r2 = max(dot(q, q), FloatP(EPS_DENOM)); // origin guard
            *s = PhiRadians(q.x(), q.y()) * FloatP(INV_TWOPI * m_su) +
                 FloatP(m_du);
            *t = enoki::acos(clamp(q.z() * enoki::rsqrt(r2), FloatP(-1.f),
                                   FloatP(1.f))) *
                     FloatP(INVPI * m_sv) +
                 FloatP(m_dv);
            return;
        }
        case Map2DKind::Cylindrical:
        {
            // Legacy t = 0.5 - 0.5*p.z with p.z unscaled.
            const Vector3fP q(m_worldToTexture.transform_affine(dg.p));
            *s = PhiRadians(q.x(), q.y()) * FloatP(INV_TWOPI * m_su) +
                 FloatP(m_du);
            *t = FloatP(0.5f) - FloatP(0.5f) * q.z();
            return;
        }
        case Map2DKind::Planar:
        {
            const Vector3fP p(dg.p.x(), dg.p.y(), dg.p.z());
            *s =
                FloatP(m_du) + dot(p, Vector3fP(m_vs.x(), m_vs.y(), m_vs.z()));
            *t =
                FloatP(m_dv) + dot(p, Vector3fP(m_vt.x(), m_vt.y(), m_vt.z()));
            return;
        }
        }
    }

    void TextureMapping2D::MapDuv(const DifferentialGeometryP &dg, FloatP *s,
                                  FloatP *t, FloatP *dsdu, FloatP *dtdu,
                                  FloatP *dsdv, FloatP *dtdv) const
    {
        Map(dg, s, t);
        switch (m_kind)
        {
        case Map2DKind::UV:
            *dsdu = FloatP(m_su);
            *dsdv = FloatP(0.f);
            *dtdu = FloatP(0.f);
            *dtdv = FloatP(m_sv);
            return;
        case Map2DKind::Spherical:
        {
            // Not the legacy Jacobian, but the correct one!
            const Vector3fP q(m_worldToTexture.transform_affine(dg.p));
            const Vector3fP dqdu(m_worldToTexture * dg.dp_du);
            const Vector3fP dqdv(m_worldToTexture * dg.dp_dv);
            const FloatP rInv = enoki::rsqrt(max(dot(q, q), FloatP(EPS_DENOM)));
            const Vector3fP p = q * rInv;
            const FloatP kS = FloatP(INV_TWOPI * m_su) /
                              max(q.x() * q.x() + q.y() * q.y(),
                                  FloatP(EPS_DENOM));
            *dsdu = (q.x() * dqdu.y() - q.y() * dqdu.x()) * kS;
            *dsdv = (q.x() * dqdv.y() - q.y() * dqdv.x()) * kS;
            // 1/sinθ is unbounded; clamp so MapDuv stays finite.
            const FloatP kT =
                FloatP(-INVPI * m_sv) /
                enoki::sqrt(max(FloatP(1.f) - p.z() * p.z(), FloatP(EPS_DENOM)));
            *dtdu = (dqdu.z() - p.z() * dot(p, dqdu)) * rInv * kT;
            *dtdv = (dqdv.z() - p.z() * dot(p, dqdv)) * rInv * kT;
            return;
        }
        case Map2DKind::Cylindrical:
        {
            // Legacy omitted 1/lenXY here.
            const Vector3fP q(m_worldToTexture.transform_affine(dg.p));
            const Vector3fP dqdu(m_worldToTexture * dg.dp_du);
            const Vector3fP dqdv(m_worldToTexture * dg.dp_dv);
            const FloatP kS = FloatP(INV_TWOPI * m_su) /
                              max(q.x() * q.x() + q.y() * q.y(),
                                  FloatP(EPS_DENOM));
            *dsdu = (q.x() * dqdu.y() - q.y() * dqdu.x()) * kS;
            *dsdv = (q.x() * dqdv.y() - q.y() * dqdv.x()) * kS;
            *dtdu = FloatP(-0.5f) * dqdu.z();
            *dtdv = FloatP(-0.5f) * dqdv.z();
            return;
        }
        case Map2DKind::Planar:
        {
            const Vector3fP vs(m_vs.x(), m_vs.y(), m_vs.z());
            const Vector3fP vt(m_vt.x(), m_vt.y(), m_vt.z());
            *dsdu = dot(dg.dp_du, vs);
            *dtdu = dot(dg.dp_du, vt);
            *dsdv = dot(dg.dp_dv, vs);
            *dtdv = dot(dg.dp_dv, vt);
            return;
        }
        }
    }

    // -----------------------------------------------------------------------
    // 3D
    // -----------------------------------------------------------------------

    TextureMapping3D TextureMapping3D::FromParams(const Transform &tex2world,
                                                  const ParamSet &tp,
                                                  const GeomXformTable *table)
    {
        TextureMapping3D m;
        m.m_table = table;
        const std::string coords = tp.FindOneString("coordinates", "global");
        if (coords == "global")
            m.m_kind = Map3DKind::Global;
        else if (coords == "uv")
            m.m_kind = Map3DKind::UV;
        else if (coords == "globalnormal")
            m.m_kind = Map3DKind::GlobalNormal;
        else if (coords == "local" || coords == "localnormal")
        {
            // Local resolves through the GeomXformTable dg.xformSlot.
            if (coords == "localnormal")
                LOG(LUX_WARNING, LUX_UNIMPLEMENT)
                    << "'localnormal' not yet evaluated (needs pre-bump "
                    << "normal); falling back to 'globalnormal'";
            m.m_kind = (coords == "local") ? Map3DKind::Local
                                           : Map3DKind::GlobalNormal;
            if (m.m_kind == Map3DKind::Local && table == nullptr)
            {
                LOG(LUX_ERROR, LUX_UNIMPLEMENT)
                    << "'local' coordinates need the scene transform table; "
                    << "falling back to 'global'";
                m.m_kind = Map3DKind::Global;
            }
        }
        else
        {
            LOG(LUX_ERROR, LUX_UNIMPLEMENT)
                << "3D texture mapping '" << coords << "' unknown";
            m.m_kind = Map3DKind::Global;
        }

        // Legacy Apply3DTextureMappingOptions: inverted scale, then rotations
        // X/Y/Z, then negated translation post multiplied in that order.
        Transform texXform = tex2world;
        const Vector3f scale =
            tp.FindOneVector("scale", Vector3f(1.f, 1.f, 1.f));
        texXform = texXform * Transform::scale(
                      Vector3f(1.f / scale.x(), 1.f / scale.y(), 1.f / scale.z()));
        const Vector3f rotate =
            tp.FindOneVector("rotate", Vector3f(0.f, 0.f, 0.f));
        texXform = texXform * Transform::rotate(Vector3f(1.f, 0.f, 0.f), rotate.x());
        texXform = texXform * Transform::rotate(Vector3f(0.f, 1.f, 0.f), rotate.y());
        texXform = texXform * Transform::rotate(Vector3f(0.f, 0.f, 1.f), rotate.z());
        const Vector3f translate =
            tp.FindOneVector("translate", Vector3f(0.f, 0.f, 0.f));
        texXform = texXform * Transform::translate(
                      Vector3f(-translate.x(), -translate.y(), -translate.z()));
        m.m_texXform = texXform;
        return m;
    }

    Point3fP TextureMapping3D::Map(const DifferentialGeometryP &dg,
                                   MaskP active) const
    {
        switch (m_kind)
        {
        case Map3DKind::Local:
        {
            // p_tex = texXform . invL2W_g . p_world, where the
            // geometry part comes from m_table->ToObject(dg.xformSlot).
            const Point3fP p_obj =
                m_table->ToObject(dg.xformSlot, dg.p, active);
            return m_texXform.transform_affine(p_obj);
        }
        case Map3DKind::UV:
            return m_texXform.transform_affine(
                Point3fP(dg.uv_u, dg.uv_v, FloatP(0.f)));
        case Map3DKind::GlobalNormal:
        {
            // Normal path uses inverse_transpose.
            const Normal3fP n = m_texXform * dg.n;
            return Point3fP(n.x(), n.y(), n.z());
        }
        case Map3DKind::Global:
        default:
            return m_texXform.transform_affine(dg.p);
        }
    }

} // namespace lux2