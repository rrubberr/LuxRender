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

#include "textures/bilerp.h"

#include "core/color/color.h"
#include "core/dynload.h"
#include "core/paramset.h"
#include "core/register.h"

#include <algorithm>
#include <enoki/array.h>

namespace lux2
{
namespace
{
// Legacy `v -= Floor2Int(v)` signed fractional part in [0, 1).
inline FloatP
Fract(const FloatP &v)
{
    return v - enoki::floor(v);
}
} // namespace

// =========================================================================
// Float
// =========================================================================

FloatP
BilerpFloatTexture::Evaluate(const DifferentialGeometryP &dg,
                             const SpectrumWavelengthsP &, MaskP) const
{
    FloatP s, t;
    map_.Map(dg, &s, &t);
    s = Fract(s);
    t = Fract(t);
    // (1-s)(1-t)v00 + (1-s)t v01 + s(1-t)v10 + st v11.
    const FloatP one(1.f);
    return (one - s) * (one - t) * FloatP(v00_) + (one - s) * t * FloatP(v01_)
           + s * (one - t) * FloatP(v10_) + s * t * FloatP(v11_);
}

void
BilerpFloatTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                           FloatP *dv) const
{
    FloatP s, t, dsdu, dtdu, dsdv, dtdv;
    map_.MapDuv(dg, &s, &t, &dsdu, &dtdu, &dsdv, &dtdv);
    s = Fract(s);
    t = Fract(t);
    const FloatP d(v00_ + v11_ - v01_ - v10_);
    *du = dsdu * (FloatP(v10_ - v00_) + t * d)
          + dtdu * (FloatP(v01_ - v00_) + s * d);
    *dv = dsdv * (FloatP(v10_ - v00_) + t * d)
          + dtdv * (FloatP(v01_ - v00_) + s * d);
}

std::optional<ValueRange>
BilerpFloatTexture::Range() const
{
    const float c[4] = { v00_, v01_, v10_, v11_ };
    return ValueRange{ *std::min_element(c, c + 4),
                       *std::max_element(c, c + 4) };
}

std::shared_ptr<FloatTexture>
BilerpFloatTexture::CreateFloatTexture(const PluginContext &ctx)
{
    const ParamSet &p = ctx.Params();
    return std::make_shared<BilerpFloatTexture>(
        TextureMapping2D::FromParams(ctx.transform, p),
        p.FindOneFloat("v00", 0.f), p.FindOneFloat("v01", 1.f),
        p.FindOneFloat("v10", 0.f), p.FindOneFloat("v11", 1.f));
}

// =========================================================================
// Color
// =========================================================================

SWCSpectrumP
BilerpColorTexture::Evaluate(const DifferentialGeometryP &dg,
                             const SpectrumWavelengthsP &sw, MaskP) const
{
    FloatP s, t;
    map_.Map(dg, &s, &t);
    s = Fract(s);
    t = Fract(t);
    const FloatP one(1.f);
    const RGBColorP rgb = (one - s) * (one - t) * v00_ + (one - s) * t * v01_
                          + s * (one - t) * v10_ + s * t * v11_;
    return RGBToSmitsSPD(rgb, sw, isIlluminant_);
}

void
BilerpColorTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                           FloatP *dv) const
{
    FloatP s, t, dsdu, dtdu, dsdv, dtdv;
    map_.MapDuv(dg, &s, &t, &dsdu, &dtdu, &dsdv, &dtdv);
    s = Fract(s);
    t = Fract(t);
    // Legacy reduces each RGB difference with Filter() for channel mean.
    const FloatP d = (v00_ + v11_ - v01_ - v10_).Filter();
    const FloatP d1 = (v10_ - v00_).Filter();
    const FloatP d2 = (v01_ - v00_).Filter();
    *du = dsdu * (d1 + t * d) + dtdu * (d2 + s * d);
    *dv = dsdv * (d1 + t * d) + dtdv * (d2 + s * d);
}

std::shared_ptr<ColorTexture>
BilerpColorTexture::CreateColorTexture(const PluginContext &ctx)
{
    const ParamSet &p = ctx.Params();
    const RGBColor c00 = p.FindOneRGBColor("v00", RGBColor(0.f));
    const RGBColor c01 = p.FindOneRGBColor("v01", RGBColor(1.f));
    const RGBColor c10 = p.FindOneRGBColor("v10", RGBColor(0.f));
    const RGBColor c11 = p.FindOneRGBColor("v11", RGBColor(1.f));
    return std::make_shared<BilerpColorTexture>(
        TextureMapping2D::FromParams(ctx.transform, p),
        RGBColorP(FloatP(c00.r()), FloatP(c00.g()), FloatP(c00.b())),
        RGBColorP(FloatP(c01.r()), FloatP(c01.g()), FloatP(c01.b())),
        RGBColorP(FloatP(c10.r()), FloatP(c10.g()), FloatP(c10.b())),
        RGBColorP(FloatP(c11.r()), FloatP(c11.g()), FloatP(c11.b())));
}

LUX2_REGISTER_FLOAT_TEXTURE(BilerpFloatTexture, "bilerp");
LUX2_REGISTER_COLOR_TEXTURE(BilerpColorTexture, "bilerp");

} // namespace lux2
