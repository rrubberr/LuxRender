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

#include "media/heterogeneous.h"

#include "core/color/color.h"
#include "core/dynload.h"
#include "core/error.h"
#include "core/material_util.h"
#include "core/paramset.h"
#include "core/register.h"
#include "textures/densitygrid.h"
#include "textures/scale.h"

namespace lux2
{
    namespace
    {
        // If `tex` is a constant times densitygrid then return the constant and the grid.
        bool MatchConstantTimesGrid(const std::shared_ptr<Texture<FloatP>> &tex,
                                    float *c, const GridField **g,
                                    const Transform **w2t)
        {
            if (auto *sc = dynamic_cast<ScaleTexture *>(tex.get()))
            {
                const auto a = sc->A()->Range(), b = sc->B()->Range();
                // A constant factor has a degenerate range.
                if (a && a->lo == a->hi)
                {
                    if (GetDensityGrid(sc->B(), g, w2t))
                    {
                        *c = a->lo;
                        return true;
                    }
                }
                else if (b && b->lo == b->hi)
                {
                    if (GetDensityGrid(sc->A(), g, w2t))
                    {
                        *c = b->lo;
                        return true;
                    }
                }
                return false;
            }
            const auto r = tex->Range();
            if (r && r->lo == r->hi && GetDensityGrid(tex, g, w2t))
            {
                *c = r->lo;
                return true;
            }
            return false;
        }
    } // namespace

    std::shared_ptr<Medium> HeterogeneousMedium::CreateMedium(
        const PluginContext &ctx)
    {
        const ParamSet &params = ctx.Params();
        auto sa = getColorTex(ctx, "sigma_a", RGBColor(0.f));
        auto ss = getColorTex(ctx, "sigma_s", RGBColor(0.f));
        const float g = params.FindOneFloat("g", 0.f);
        params.FindOneFloat("stepsize", 1.f); // legacy; unused by tracking

        // Optional emission.
        auto le = getColorTex(ctx, "Le", RGBColor(0.f));
        const bool emissive =
            le->Range().value_or(ValueRange{0.f, 0.f}).hi > 0.f;

        // Global majorant.
        float sigBar = params.FindOneFloat("majorant", 0.f);
        if (!(sigBar > 0.f))
        {
            const auto a = sa->Range(), s = ss->Range();
            if (!a || !s)
            {
                LOG(LUX_ERROR, LUX_SYNTAX)
                    << "heterogeneous medium: cannot bound sigma_a/sigma_s; "
                       "supply an explicit \"majorant\"";
                return nullptr;
            }
            sigBar = 1.001f * (std::max(a->hi, 0.f) + std::max(s->hi, 0.f));
        }

        // The collision estimator only sees emission where sigBar > 0.
        if (emissive && !(sigBar > 0.f))
            LOG(LUX_WARNING, LUX_SYNTAX)
                << "heterogeneous medium: emissive with zero extinction; its "
                   "emission is not sampled";

        auto med = std::make_shared<HeterogeneousMedium>(sa, ss,
                                                         emissive ? le : nullptr,
                                                         g, sigBar);
        med->SetEmissive(emissive);

        // Cell majorant grid..
        const GridField *ga = nullptr, *gs = nullptr;
        const Transform *w2ta = nullptr, *w2ts = nullptr;
        float ca = 0.f, cs = 0.f;
        if (MatchConstantTimesGrid(sa, &ca, &ga, &w2ta) &&
            MatchConstantTimesGrid(ss, &cs, &gs, &w2ts) && ga == gs &&
            (*w2ta == *w2ts) &&
            (ga->Wrap() == GridField::WRAP_BLACK ||
             ga->Wrap() == GridField::WRAP_CLAMP))
        {
            MajorantGrid mg;
            ga->BuildMajorantGrid(mg, 32);
            med->SetMajorantGrid(mg, *w2ta, ca + cs);
        }

        return med;
    }

} // namespace lux2

LUX2_REGISTER_MEDIUM(lux2::HeterogeneousMedium, "heterogeneous");
