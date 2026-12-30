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
inline FloatP
PhiRadians(const FloatP &x, const FloatP &y)
{
    const FloatP p = enoki::atan2(y, x);
    return select(p < FloatP(0.f), p + FloatP(TWOPI), p);
}
} // namespace

// -----------------------------------------------------------------------
// 2D
// -----------------------------------------------------------------------

TextureMapping2D
TextureMapping2D::FromParams(const Transform &tex2world, const ParamSet &tp)
{
    const std::string type = tp.FindOneString("mapping", "uv");
    TextureMapping2D m;
    if (type == "uv")
        {
            m.kind_ = Map2DKind::UV;
            m.su_ = tp.FindOneFloat("uscale", 1.f);
            m.sv_ = tp.FindOneFloat("vscale", 1.f);
            m.du_ = tp.FindOneFloat("udelta", 0.f);
            m.dv_ = tp.FindOneFloat("vdelta", 0.f);
        }
    else if (type == "spherical")
        {
            m.kind_ = Map2DKind::Spherical;
            m.su_ = tp.FindOneFloat("uscale", 1.f);
            m.sv_ = tp.FindOneFloat("vscale", 1.f);
            m.du_ = tp.FindOneFloat("udelta", 0.f);
            m.dv_ = tp.FindOneFloat("vdelta", 0.f);
            m.worldToTexture_ = tex2world.inverse();
        }
    else if (type == "cylindrical")
        {
            m.kind_ = Map2DKind::Cylindrical;
            m.su_ = tp.FindOneFloat("uscale", 1.f);
            m.du_ = tp.FindOneFloat("udelta", 0.f);
            m.worldToTexture_ = tex2world.inverse();
        }
    else if (type == "planar")
        {
            m.kind_ = Map2DKind::Planar;
            m.vs_ = tp.FindOneVector("v1", Vector3f(1.f, 0.f, 0.f));
            m.vt_ = tp.FindOneVector("v2", Vector3f(0.f, 1.f, 0.f));
            m.du_ = tp.FindOneFloat("udelta", 0.f);
            m.dv_ = tp.FindOneFloat("vdelta", 0.f);
        }
    else
        {
            LOG(LUX_ERROR, LUX_UNIMPLEMENT)
                << "2D texture mapping '" << type << "' unknown";
            m.kind_ = Map2DKind::UV;
        }
    return m;
}

void
TextureMapping2D::Map(const DifferentialGeometryP &dg, FloatP *s,
                      FloatP *t) const
{
    switch (kind_)
        {
        case Map2DKind::UV:
            *s = dg.uv_u * FloatP(su_) + FloatP(du_);
            *t = dg.uv_v * FloatP(sv_) + FloatP(dv_);
            return;
        case Map2DKind::Spherical:
            {
                // tex2world is always affine.
                const Vector3fP q(worldToTexture_.transform_affine(dg.p));
                const FloatP r2
                    = max(dot(q, q), FloatP(EPS_DENOM)); // origin guard
                *s = PhiRadians(q.x(), q.y()) * FloatP(INV_TWOPI * su_)
                     + FloatP(du_);
                *t = enoki::acos(clamp(q.z() * enoki::rsqrt(r2), FloatP(-1.f),
                                       FloatP(1.f)))
                         * FloatP(INVPI * sv_)
                     + FloatP(dv_);
                return;
            }
        case Map2DKind::Cylindrical:
            {
                // Legacy t = 0.5 - 0.5*p.z with p.z unscaled.
                const Vector3fP q(worldToTexture_.transform_affine(dg.p));
                *s = PhiRadians(q.x(), q.y()) * FloatP(INV_TWOPI * su_)
                     + FloatP(du_);
                *t = FloatP(0.5f) - FloatP(0.5f) * q.z();
                return;
            }
        case Map2DKind::Planar:
            {
                const Vector3fP p(dg.p.x(), dg.p.y(), dg.p.z());
                *s = FloatP(du_) + dot(p, Vector3fP(vs_.x(), vs_.y(), vs_.z()));
                *t = FloatP(dv_) + dot(p, Vector3fP(vt_.x(), vt_.y(), vt_.z()));
                return;
            }
        }
}

void
TextureMapping2D::MapDuv(const DifferentialGeometryP &dg, FloatP *s, FloatP *t,
                         FloatP *dsdu, FloatP *dtdu, FloatP *dsdv,
                         FloatP *dtdv) const
{
    Map(dg, s, t);
    switch (kind_)
        {
        case Map2DKind::UV:
            *dsdu = FloatP(su_);
            *dsdv = FloatP(0.f);
            *dtdu = FloatP(0.f);
            *dtdv = FloatP(sv_);
            return;
        case Map2DKind::Spherical:
            {
                // Not the legacy Jacobian, but the correct one!
                const Vector3fP q(worldToTexture_.transform_affine(dg.p));
                const Vector3fP dqdu(worldToTexture_ * dg.dp_du);
                const Vector3fP dqdv(worldToTexture_ * dg.dp_dv);
                const FloatP rInv
                    = enoki::rsqrt(max(dot(q, q), FloatP(EPS_DENOM)));
                const Vector3fP p = q * rInv;
                const FloatP kS
                    = FloatP(INV_TWOPI * su_)
                      / max(q.x() * q.x() + q.y() * q.y(), FloatP(EPS_DENOM));
                *dsdu = (q.x() * dqdu.y() - q.y() * dqdu.x()) * kS;
                *dsdv = (q.x() * dqdv.y() - q.y() * dqdv.x()) * kS;
                // 1/sinθ is unbounded; clamp so MapDuv stays finite.
                const FloatP kT = FloatP(-INVPI * sv_)
                                  / enoki::sqrt(max(FloatP(1.f) - p.z() * p.z(),
                                                    FloatP(EPS_DENOM)));
                *dtdu = (dqdu.z() - p.z() * dot(p, dqdu)) * rInv * kT;
                *dtdv = (dqdv.z() - p.z() * dot(p, dqdv)) * rInv * kT;
                return;
            }
        case Map2DKind::Cylindrical:
            {
                // Legacy omitted 1/lenXY here.
                const Vector3fP q(worldToTexture_.transform_affine(dg.p));
                const Vector3fP dqdu(worldToTexture_ * dg.dp_du);
                const Vector3fP dqdv(worldToTexture_ * dg.dp_dv);
                const FloatP kS
                    = FloatP(INV_TWOPI * su_)
                      / max(q.x() * q.x() + q.y() * q.y(), FloatP(EPS_DENOM));
                *dsdu = (q.x() * dqdu.y() - q.y() * dqdu.x()) * kS;
                *dsdv = (q.x() * dqdv.y() - q.y() * dqdv.x()) * kS;
                *dtdu = FloatP(-0.5f) * dqdu.z();
                *dtdv = FloatP(-0.5f) * dqdv.z();
                return;
            }
        case Map2DKind::Planar:
            {
                const Vector3fP vs(vs_.x(), vs_.y(), vs_.z());
                const Vector3fP vt(vt_.x(), vt_.y(), vt_.z());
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

TextureMapping3D
TextureMapping3D::FromParams(const Transform &tex2world, const ParamSet &tp,
                             const GeomXformTable *table)
{
    TextureMapping3D m;
    m.table_ = table;
    const std::string coords = tp.FindOneString("coordinates", "global");
    if (coords == "global")
        m.kind_ = Map3DKind::Global;
    else if (coords == "uv")
        m.kind_ = Map3DKind::UV;
    else if (coords == "globalnormal")
        m.kind_ = Map3DKind::GlobalNormal;
    else if (coords == "local" || coords == "localnormal")
        {
            // Local resolves through the GeomXformTable dg.xformSlot.
            if (coords == "localnormal")
                LOG(LUX_WARNING, LUX_UNIMPLEMENT)
                    << "'localnormal' not yet evaluated (needs pre-bump "
                    << "normal); falling back to 'globalnormal'";
            m.kind_ = (coords == "local") ? Map3DKind::Local
                                          : Map3DKind::GlobalNormal;
            if (m.kind_ == Map3DKind::Local && table == nullptr)
                {
                    LOG(LUX_ERROR, LUX_UNIMPLEMENT)
                        << "'local' coordinates need the scene transform table; "
                        << "falling back to 'global'";
                    m.kind_ = Map3DKind::Global;
                }
        }
    else
        {
            LOG(LUX_ERROR, LUX_UNIMPLEMENT)
                << "3D texture mapping '" << coords << "' unknown";
            m.kind_ = Map3DKind::Global;
        }

    // Legacy Apply3DTextureMappingOptions: inverted scale, then rotations
    // X/Y/Z, then negated translation post multiplied in that order.
    Transform texXform = tex2world;
    const Vector3f scale = tp.FindOneVector("scale", Vector3f(1.f, 1.f, 1.f));
    texXform = texXform
               * Transform::scale(
                   Vector3f(1.f / scale.x(), 1.f / scale.y(), 1.f / scale.z()));
    const Vector3f rotate = tp.FindOneVector("rotate", Vector3f(0.f, 0.f, 0.f));
    texXform
        = texXform * Transform::rotate(Vector3f(1.f, 0.f, 0.f), rotate.x());
    texXform
        = texXform * Transform::rotate(Vector3f(0.f, 1.f, 0.f), rotate.y());
    texXform
        = texXform * Transform::rotate(Vector3f(0.f, 0.f, 1.f), rotate.z());
    const Vector3f translate
        = tp.FindOneVector("translate", Vector3f(0.f, 0.f, 0.f));
    texXform = texXform
               * Transform::translate(
                   Vector3f(-translate.x(), -translate.y(), -translate.z()));
    m.texXform_ = texXform;
    return m;
}

Point3fP
TextureMapping3D::Map(const DifferentialGeometryP &dg, MaskP active) const
{
    switch (kind_)
        {
        case Map3DKind::Local:
            {
                // p_tex = texXform . invL2W_g . p_world, where the
                // geometry part comes from table_->ToObject(dg.xformSlot).
                const Point3fP p_obj
                    = table_->ToObject(dg.xformSlot, dg.p, active);
                return texXform_.transform_affine(p_obj);
            }
        case Map3DKind::UV:
            return texXform_.transform_affine(
                Point3fP(dg.uv_u, dg.uv_v, FloatP(0.f)));
        case Map3DKind::GlobalNormal:
            {
                // Normal path uses inverse_transpose.
                const Normal3fP n = texXform_ * dg.n;
                return Point3fP(n.x(), n.y(), n.z());
            }
        case Map3DKind::Global:
        default:
            return texXform_.transform_affine(dg.p);
        }
}

} // namespace lux2