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

#include "textures/checkerboard.h"

#include "core/color/color.h"
#include "core/dynload.h"
#include "core/paramset.h"
#include "core/register.h"
#include "textures/constant.h"

#include <enoki/array.h>
#include <memory>
#include <string>

namespace lux2
{
namespace
{
// Resolve a float texture, defaulting to fdef.
std::shared_ptr<Texture<FloatP>>
resolveFloatTex(const PluginContext &ctx, const char *name, float fdef)
{
    const ParamSet &p = ctx.Params();
    const std::string ref = p.FindTexture(name);
    if (!ref.empty() && ctx.floatTextures)
        {
            auto it = ctx.floatTextures->find(ref);
            if (it != ctx.floatTextures->end())
                return it->second;
        }
    return std::make_shared<ConstantTexture<FloatP>>(
        FloatP(p.FindOneFloat(name, fdef)));
}

// Resolve a color texture (named or constant RGB), defaulting to cdef.
std::shared_ptr<Texture<FloatP>>
resolveColorTex(const PluginContext &ctx, const char *name,
                const RGBColor &cdef)
{
    const ParamSet &p = ctx.Params();
    const std::string ref = p.FindTexture(name);
    if (!ref.empty())
        {
            if (ctx.colorTextures)
                {
                    auto it = ctx.colorTextures->find(ref);
                    if (it != ctx.colorTextures->end())
                        return it->second;
                }
            if (ctx.floatTextures)
                {
                    auto it = ctx.floatTextures->find(ref);
                    if (it != ctx.floatTextures->end())
                        return it->second;
                }
        }
    const RGBColor rgb = p.FindOneRGBColor(name, cdef);
    return std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(rgb.r()), FloatP(rgb.g()), FloatP(rgb.b())));
}

// "dimension" parameter of 2 or 3. Anything else warns -> 2.
int
ReadDimension(const ParamSet &p)
{
    const int dim = p.FindOneInt("dimension", 2);
    if (dim == 2 || dim == 3)
        return dim;
    LOG(LUX_ERROR, LUX_UNIMPLEMENT)
        << dim << " dimensional checkerboard texture not supported";
    return 2;
}

// Signed cell index and fractional offset within the cell.
inline void
CellCoord(const FloatP &v, Int32P *cell, FloatP *frac)
{
    *cell = enoki::floor2int<Int32P>(v); // floored value is an integer
    *frac = v - enoki::floor(v);         // [0, 1)
}
} // namespace

MaskP
CheckerboardCore::FirstCheck(const DifferentialGeometryP &dg,
                             MaskP active) const
{
    if (is3D_)
        {
            const Point3fP p = map3_.Map(dg, active);
            const Int32P ix = enoki::floor2int<Int32P>(p.x());
            const Int32P iy = enoki::floor2int<Int32P>(p.y());
            const Int32P iz = enoki::floor2int<Int32P>(p.z());
            return eq((ix + iy + iz) & Int32P(1), Int32P(0));
        }
    FloatP s, t;
    map2_.Map(dg, &s, &t);
    const Int32P is = enoki::floor2int<Int32P>(s);
    const Int32P it = enoki::floor2int<Int32P>(t);
    return eq((is + it) & Int32P(1), Int32P(0));
}

void
CheckerboardCore::MapDuvJacobian(const DifferentialGeometryP &dg, FloatP *dsdu,
                                 FloatP *dtdu, FloatP *dsdv, FloatP *dtdv) const
{
    FloatP s, t;
    map2_.MapDuv(dg, &s, &t, dsdu, dtdu, dsdv, dtdv);
}

// =========================================================================
// Float
// =========================================================================

FloatP
CheckerboardFloatTexture::Evaluate(const DifferentialGeometryP &dg,
                                   const SpectrumWavelengthsP &sw,
                                   MaskP active) const
{
    const MaskP first = FirstCheck(dg, active);
    return select(first, tex1_->Evaluate(dg, sw, active),
                  tex2_->Evaluate(dg, sw, active));
}

void
CheckerboardFloatTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                                 FloatP *dv) const
{
    // 3D has no MapDuv (REV4): fall back to the active sub-texture only.
    if (is3D_)
        {
            const MaskP first = FirstCheck(dg, MaskP(true));
            const FloatP d1u = [&]
                {
                    FloatP a, b;
                    tex1_->GetDuv(dg, &a, &b);
                    return a;
                }();
            const FloatP d1v = [&]
                {
                    FloatP a, b;
                    tex1_->GetDuv(dg, &a, &b);
                    return b;
                }();
            const FloatP d2u = [&]
                {
                    FloatP a, b;
                    tex2_->GetDuv(dg, &a, &b);
                    return a;
                }();
            const FloatP d2v = [&]
                {
                    FloatP a, b;
                    tex2_->GetDuv(dg, &a, &b);
                    return b;
                }();
            *du = select(first, d1u, d2u);
            *dv = select(first, d1v, d2v);
            return;
        }

    FloatP s, t, dsdu, dtdu, dsdv, dtdv;
    map2_.MapDuv(dg, &s, &t, &dsdu, &dtdu, &dsdv, &dtdv);
    Int32P is, it;
    FloatP fs, ft;
    CellCoord(s, &is, &fs);
    CellCoord(t, &it, &ft);
    const MaskP first = eq((is + it) & Int32P(1), Int32P(0));

    // Base gradient from the active texture.
    FloatP bu1, bv1, bu2, bv2;
    tex1_->GetDuv(dg, &bu1, &bv1);
    tex2_->GetDuv(dg, &bu2, &bv2);
    *du = select(first, bu1, bu2);
    *dv = select(first, bv1, bv2);

    // Edge correction across cell boundaries (legacy delta == 1).
    const FloatP ds = dsdu + dsdv;
    const FloatP dt = dtdu + dtdv;
    const MaskP bs
        = (fs < ds * FloatP(0.5f)) || (fs > FloatP(1.f) - ds * FloatP(0.5f));
    const MaskP bt
        = (ft < dt * FloatP(0.5f)) || (ft > FloatP(1.f) - dt * FloatP(0.5f));
    const FloatP d = tex2_->Evaluate(dg, SpectrumWavelengthsP())
                     - tex1_->Evaluate(dg, SpectrumWavelengthsP());

    const MaskP sgnS = bs && (first != (fs < FloatP(0.5f)));
    *du = select(sgnS, *du + d * dsdu, *du - d * dsdu);
    *dv = select(sgnS, *dv + d * dsdv, *dv - d * dsdv);

    const MaskP sgnT = bt && (first != (ft < FloatP(0.5f)));
    *du = select(sgnT, *du + d * dtdu, *du - d * dtdu);
    *dv = select(sgnT, *dv + d * dtdv, *dv - d * dtdv);
}

std::shared_ptr<FloatTexture>
CheckerboardFloatTexture::CreateFloatTexture(const PluginContext &ctx)
{
    const int dim = ReadDimension(ctx.Params());
    auto tex1 = resolveFloatTex(ctx, "tex1", 1.f);
    auto tex2 = resolveFloatTex(ctx, "tex2", 0.f);
    if (dim == 3)
        return std::make_shared<CheckerboardFloatTexture>(
            TextureMapping2D::UV(),
            TextureMapping3D::FromParams(ctx.transform, ctx.Params(),
                                         ctx.geomXforms),
            true, std::move(tex1), std::move(tex2));
    return std::make_shared<CheckerboardFloatTexture>(
        TextureMapping2D::FromParams(ctx.transform, ctx.Params()),
        TextureMapping3D::Global(Transform()), false, std::move(tex1),
        std::move(tex2));
}

// =========================================================================
// Color
// =========================================================================

SWCSpectrumP
CheckerboardColorTexture::Evaluate(const DifferentialGeometryP &dg,
                                   const SpectrumWavelengthsP &sw,
                                   MaskP active) const
{
    const MaskP first = FirstCheck(dg, active);
    return select(first, tex1_->Evaluate(dg, sw, active),
                  tex2_->Evaluate(dg, sw, active));
}

void
CheckerboardColorTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                                 FloatP *dv) const
{
    if (is3D_)
        {
            const MaskP first = FirstCheck(dg, MaskP(true));
            const FloatP d1u = [&]
                {
                    FloatP a, b;
                    tex1_->GetDuv(dg, &a, &b);
                    return a;
                }();
            const FloatP d1v = [&]
                {
                    FloatP a, b;
                    tex1_->GetDuv(dg, &a, &b);
                    return b;
                }();
            const FloatP d2u = [&]
                {
                    FloatP a, b;
                    tex2_->GetDuv(dg, &a, &b);
                    return a;
                }();
            const FloatP d2v = [&]
                {
                    FloatP a, b;
                    tex2_->GetDuv(dg, &a, &b);
                    return b;
                }();
            *du = select(first, d1u, d2u);
            *dv = select(first, d1v, d2v);
            return;
        }

    FloatP s, t, dsdu, dtdu, dsdv, dtdv;
    map2_.MapDuv(dg, &s, &t, &dsdu, &dtdu, &dsdv, &dtdv);
    Int32P is, it;
    FloatP fs, ft;
    CellCoord(s, &is, &fs);
    CellCoord(t, &it, &ft);
    const MaskP first = eq((is + it) & Int32P(1), Int32P(0));

    FloatP bu1, bv1, bu2, bv2;
    tex1_->GetDuv(dg, &bu1, &bv1);
    tex2_->GetDuv(dg, &bu2, &bv2);
    *du = select(first, bu1, bu2);
    *dv = select(first, bv1, bv2);

    const FloatP ds = dsdu + dsdv;
    const FloatP dt = dtdu + dtdv;
    const MaskP bs
        = (fs < ds * FloatP(0.5f)) || (fs > FloatP(1.f) - ds * FloatP(0.5f));
    const MaskP bt
        = (ft < dt * FloatP(0.5f)) || (ft > FloatP(1.f) - dt * FloatP(0.5f));
    // A default constructed sw has no wavelengths.
    SpectrumWavelengthsP refSw;
    refSw.FromWavelength(FloatP(550.f));
    const FloatP d = tex2_->Evaluate(dg, refSw) - tex1_->Evaluate(dg, refSw);

    const MaskP sgnS = bs && (first != (fs < FloatP(0.5f)));
    *du = select(sgnS, *du + d * dsdu, *du - d * dsdu);
    *dv = select(sgnS, *dv + d * dsdv, *dv - d * dsdv);

    const MaskP sgnT = bt && (first != (ft < FloatP(0.5f)));
    *du = select(sgnT, *du + d * dtdu, *du - d * dtdu);
    *dv = select(sgnT, *dv + d * dtdv, *dv - d * dtdv);
}

std::shared_ptr<ColorTexture>
CheckerboardColorTexture::CreateColorTexture(const PluginContext &ctx)
{
    const int dim = ReadDimension(ctx.Params());
    auto tex1 = resolveColorTex(ctx, "tex1", RGBColor(1.f));
    auto tex2 = resolveColorTex(ctx, "tex2", RGBColor(0.f));
    if (dim == 3)
        return std::make_shared<CheckerboardColorTexture>(
            TextureMapping2D::UV(),
            TextureMapping3D::FromParams(ctx.transform, ctx.Params(),
                                         ctx.geomXforms),
            true, std::move(tex1), std::move(tex2));
    return std::make_shared<CheckerboardColorTexture>(
        TextureMapping2D::FromParams(ctx.transform, ctx.Params()),
        TextureMapping3D::Global(Transform()), false, std::move(tex1),
        std::move(tex2));
}

LUX2_REGISTER_FLOAT_TEXTURE(CheckerboardFloatTexture, "checkerboard");
LUX2_REGISTER_COLOR_TEXTURE(CheckerboardColorTexture, "checkerboard");

} // namespace lux2
