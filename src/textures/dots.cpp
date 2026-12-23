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

#include "textures/dots.h"

#include "core/dynload.h"
#include "core/material_util.h"
#include "core/noise.h"
#include "core/paramset.h"
#include "core/register.h"

#include <enoki/array.h>

namespace lux2
{
    namespace
    {
        // Dot parameters shared by Evaluate and GetDuv.
        struct DotCell
        {
            FloatP sCell, tCell;   // floored cell centers (float)
            FloatP sCenter, tCenter;
            FloatP ds, dt, r2;
            MaskP hasDot;          // noise > 0 for this cell
            MaskP inside;          // hasDot && within radius
        };

        // radius / maxShift are load bearing legacy constants.
        constexpr float DOT_RADIUS = .35f;
        constexpr float DOT_MAX_SHIFT = 0.5f - DOT_RADIUS;

        DotCell ComputeDots(const FloatP &s, const FloatP &t)
        {
            DotCell c;
            // sCell = floor(s + .5), kept as a floored float (legacy Floor2Int).
            c.sCell = enoki::floor(s + FloatP(.5f));
            c.tCell = enoki::floor(t + FloatP(.5f));

            c.hasDot = noise::Noise(c.sCell + FloatP(.5f),
                                    c.tCell + FloatP(.5f)) > FloatP(0.f);
            const FloatP maxShift(DOT_MAX_SHIFT);
            c.sCenter = c.sCell +
                        maxShift * noise::Noise(c.sCell + FloatP(1.5f),
                                                c.tCell + FloatP(2.8f));
            c.tCenter = c.tCell +
                        maxShift * noise::Noise(c.sCell + FloatP(4.5f),
                                                c.tCell + FloatP(9.8f));
            c.ds = s - c.sCenter;
            c.dt = t - c.tCenter;
            c.r2 = c.ds * c.ds + c.dt * c.dt;
            c.inside = c.hasDot && (c.r2 < FloatP(DOT_RADIUS * DOT_RADIUS));
            return c;
        }
    } // namespace

    FloatP DotsFloatTexture::Evaluate(const DifferentialGeometryP &dg,
                                      const SpectrumWavelengthsP &sw,
                                      MaskP active) const
    {
        FloatP s, t;
        m_map.Map(dg, &s, &t);
        const DotCell c = ComputeDots(s, t);
        return select(c.inside, m_inside->Evaluate(dg, sw, active),
                      m_outside->Evaluate(dg, sw, active));
    }

    void DotsFloatTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                                  FloatP *dv) const
    {
        // Edge term's sqrt(r2)*delta becomes sqrt(r2).
        FloatP s, t, dsdu, dtdu, dsdv, dtdv;
        m_map.MapDuv(dg, &s, &t, &dsdu, &dtdu, &dsdv, &dtdv);
        const DotCell c = ComputeDots(s, t);

        // Flip the Jacobian by the quadrant.
        FloatP su = dsdu, sv = dsdv, tu = dtdu, tv = dtdv;
        su = select(c.ds < FloatP(0.f), -su, su);
        sv = select(c.ds < FloatP(0.f), -sv, sv);
        tu = select(c.dt < FloatP(0.f), -tu, tu);
        tv = select(c.dt < FloatP(0.f), -tv, tv);

        const FloatP dst = abs(dsdu) + abs(dsdv) + abs(dtdu) + abs(dtdv);
        const FloatP dst2 = dst * dst * .25f;
        const FloatP radius(DOT_RADIUS);
        const FloatP radius2(radius * radius);

        // Base gradient from the active texture.
        FloatP bu1, bv1, bu2, bv2;
        m_inside->GetDuv(dg, &bu1, &bv1);
        m_outside->GetDuv(dg, &bu2, &bv2);
        *du = select(c.inside, bu1, bu2);
        *dv = select(c.inside, bv1, bv2);

        // Edge correction only where a dot exists.
        const FloatP r = enoki::sqrt(max(c.r2, FloatP(EPS_DENOM)));
        const FloatP d = (m_outside->Evaluate(dg, SpectrumWavelengthsP()) -
                          m_inside->Evaluate(dg, SpectrumWavelengthsP())) /
                         max(r, FloatP(EPS_DENOM));

        // Inside branch r2 > radius2 + dst2 - dst*radius.
        const MaskP insideEdge =
            c.inside && (c.r2 > radius2 + dst2 - dst * radius);
        *du = select(insideEdge, *du + d * (su + tu), *du);
        *dv = select(insideEdge, *dv + d * (sv + tv), *dv);

        // Outside branch r2 < radius2 + dst2 + dst*radius.
        const MaskP outsideEdge =
            !c.inside && c.hasDot && (c.r2 < radius2 + dst2 + dst * radius);
        *du = select(outsideEdge, *du - d * (su + tu), *du);
        *dv = select(outsideEdge, *dv - d * (sv + tv), *dv);
    }

    std::shared_ptr<FloatTexture> DotsFloatTexture::CreateFloatTexture(
        const PluginContext &ctx)
    {
        auto inside = getFloatTex(ctx, "inside", 1.f);
        auto outside = getFloatTex(ctx, "outside", 0.f);
        return std::make_shared<DotsFloatTexture>(
            TextureMapping2D::FromParams(ctx.transform, ctx.Params()),
            std::move(inside), std::move(outside));
    }

    LUX2_REGISTER_FLOAT_TEXTURE(DotsFloatTexture, "dots");

} // namespace lux2
