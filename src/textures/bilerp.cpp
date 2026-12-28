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
        inline FloatP Fract(const FloatP &v) { return v - enoki::floor(v); }
    } // namespace

    // =========================================================================
    // Float
    // =========================================================================

    FloatP BilerpFloatTexture::Evaluate(const DifferentialGeometryP &dg,
                                        const SpectrumWavelengthsP &,
                                        MaskP) const
    {
        FloatP s, t;
        m_map.Map(dg, &s, &t);
        s = Fract(s);
        t = Fract(t);
        // (1-s)(1-t)v00 + (1-s)t v01 + s(1-t)v10 + st v11.
        const FloatP one(1.f);
        return (one - s) * (one - t) * FloatP(m_v00) +
               (one - s) * t * FloatP(m_v01) +
               s * (one - t) * FloatP(m_v10) +
               s * t * FloatP(m_v11);
    }

    void BilerpFloatTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                                    FloatP *dv) const
    {
        FloatP s, t, dsdu, dtdu, dsdv, dtdv;
        m_map.MapDuv(dg, &s, &t, &dsdu, &dtdu, &dsdv, &dtdv);
        s = Fract(s);
        t = Fract(t);
        const FloatP d(m_v00 + m_v11 - m_v01 - m_v10);
        *du = dsdu * (FloatP(m_v10 - m_v00) + t * d) +
              dtdu * (FloatP(m_v01 - m_v00) + s * d);
        *dv = dsdv * (FloatP(m_v10 - m_v00) + t * d) +
              dtdv * (FloatP(m_v01 - m_v00) + s * d);
    }

    std::optional<ValueRange> BilerpFloatTexture::Range() const
    {
        const float c[4] = {m_v00, m_v01, m_v10, m_v11};
        return ValueRange{*std::min_element(c, c + 4),
                          *std::max_element(c, c + 4)};
    }

    std::shared_ptr<FloatTexture> BilerpFloatTexture::CreateFloatTexture(
        const PluginContext &ctx)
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

    SWCSpectrumP BilerpColorTexture::Evaluate(const DifferentialGeometryP &dg,
                                              const SpectrumWavelengthsP &sw,
                                              MaskP) const
    {
        FloatP s, t;
        m_map.Map(dg, &s, &t);
        s = Fract(s);
        t = Fract(t);
        const FloatP one(1.f);
        const RGBColorP rgb = (one - s) * (one - t) * m_v00 +
                              (one - s) * t * m_v01 +
                              s * (one - t) * m_v10 +
                              s * t * m_v11;
        return RGBToSmitsSPD(rgb, sw, m_isIlluminant);
    }

    void BilerpColorTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                                    FloatP *dv) const
    {
        FloatP s, t, dsdu, dtdu, dsdv, dtdv;
        m_map.MapDuv(dg, &s, &t, &dsdu, &dtdu, &dsdv, &dtdv);
        s = Fract(s);
        t = Fract(t);
        // Legacy reduces each RGB difference with Filter() for channel mean.
        const FloatP d = (m_v00 + m_v11 - m_v01 - m_v10).Filter();
        const FloatP d1 = (m_v10 - m_v00).Filter();
        const FloatP d2 = (m_v01 - m_v00).Filter();
        *du = dsdu * (d1 + t * d) + dtdu * (d2 + s * d);
        *dv = dsdv * (d1 + t * d) + dtdv * (d2 + s * d);
    }

    std::shared_ptr<ColorTexture> BilerpColorTexture::CreateColorTexture(
        const PluginContext &ctx)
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
