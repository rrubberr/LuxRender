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

#include "textures/brick.h"

#include "core/color/color.h"
#include "core/dynload.h"
#include "core/material_util.h"
#include "core/paramset.h"
#include "core/register.h"
#include "textures/noise_bump.h"

#include <enoki/array.h>

namespace lux2
{
namespace
{
// Legacy BRICK_EPSILON.
constexpr float BRICK_EPSILON = 1e-3f;

MasonryBond
BondFromString(const std::string &b, float &run, float &offX, float &offY,
               float &offZ)
{
    // Defaults offset (0,0,0); the running/default case overrides it.
    if (b == "stacked")
        {
            run = 0.f;
            return MasonryBond::Running;
        }
    if (b == "flemish")
        return MasonryBond::Flemish;
    if (b == "english")
        {
            run = 0.25f;
            return MasonryBond::English;
        }
    if (b == "herringbone")
        return MasonryBond::Herringbone;
    if (b == "basket")
        return MasonryBond::Basket;
    if (b == "chain link")
        {
            run = 1.25f;
            offX = .25f;
            offY = -1.f;
            offZ = 0.f;
            return MasonryBond::Ketting;
        }
    // Unknown -> running with the legacy default offset.
    offX = 0.f;
    offY = -0.5f;
    offZ = 0.f;
    return MasonryBond::Running;
}
} // namespace

BrickCore::BrickCore(const TextureMapping3D &map,
                     std::shared_ptr<Texture<FloatP>> tex1,
                     std::shared_ptr<Texture<FloatP>> tex2,
                     std::shared_ptr<Texture<FloatP>> tex3, float brickWidth,
                     float brickHeight, float brickDepth, float mortarSize,
                     float run, MasonryBond bond, float offX, float offY,
                     float offZ)
    : map_(map), tex1_(std::move(tex1)), tex2_(std::move(tex2)),
      tex3_(std::move(tex3)), brickWidth_(brickWidth),
      brickHeight_(brickHeight), brickDepth_(brickDepth),
      mortarSize_(mortarSize), run_(run), bond_(bond), offX_(offX), offY_(offY),
      offZ_(offZ), proportion_(1.f), invProportion_(1.f)
{
    if (bond_ == MasonryBond::Herringbone || bond_ == MasonryBond::Basket)
        {
            proportion_ = std::floor(brickWidth_ / brickHeight_);
            brickDepth_ = brickHeight_ = brickWidth_;
            invProportion_ = 1.f / proportion_;
        }
    mortarW_ = mortarSize_ / brickWidth_;
    mortarH_ = mortarSize_ / brickHeight_;
    mortarD_ = mortarSize_ / brickDepth_;
}

BrickCore::BondResult
BrickCore::EvalBond(const Point3fP &P) const
{
    // Normalize per legacy x/width, y/depth, z/height (note the y/z swap),
    // then apply the bond offset.
    FloatP px = P.x() / FloatP(brickWidth_);
    FloatP py = P.y() / FloatP(brickDepth_);
    FloatP pz = P.z() / FloatP(brickHeight_);
    px += FloatP(offX_);
    py += FloatP(offY_);
    pz += FloatP(offZ_);

    const FloatP mortarW(mortarW_), mortarH(mortarH_), mortarD(mortarD_),
        run(run_);

    FloatP ix(0.f), iy(0.f), iz(0.f);
    FloatP bx(0.f), by(0.f), bz(0.f);
    MaskP isBrick(true);

    switch (bond_)
        {
        case MasonryBond::Running:
            {
                iz = enoki::floor(pz);
                bx = px + iz * run;
                by = py - iz * run;
                ix = enoki::floor(bx);
                iy = enoki::floor(by);
                bz = pz - iz;
                bx -= ix;
                by -= iy;
                isBrick = (bz > mortarH) && (by > mortarD) && (bx > mortarW);
                break;
            }
        case MasonryBond::Flemish:
        case MasonryBond::Ketting:
            {
                // RunningAlternate, nWhole = 1 (Flemish) or 2 (Ketting).
                const int nWhole = (bond_ == MasonryBond::Flemish) ? 1 : 2;
                const FloatP sub(float(nWhole + 0.5f));
                const FloatP rsub(std::ceil(float(nWhole + 0.5f)));
                iz = enoki::floor(pz);
                bx = (px + iz * run) / sub;
                by = (py + iz * run) / sub;
                ix = enoki::floor(bx);
                iy = enoki::floor(by);
                bx = (bx - ix) * sub;
                by = (by - iy) * sub;
                bz = (pz - iz) * sub;
                ix += enoki::floor(bx) / rsub;
                iy += enoki::floor(by) / rsub;
                bx -= enoki::floor(bx);
                by -= enoki::floor(by);
                isBrick = (bz > mortarH) && (by > mortarD) && (bx > mortarW);
                break;
            }
        case MasonryBond::English:
            {
                iz = enoki::floor(pz);
                bx = px + iz * run;
                by = py - iz * run;
                ix = enoki::floor(bx);
                iy = enoki::floor(by);
                bz = pz - iz;
                const FloatP divider
                    = enoki::floor(enoki::fmod(enoki::abs(iz), FloatP(2.f)))
                      + FloatP(1.f);
                bx = (divider * bx - enoki::floor(divider * bx)) / divider;
                by = (divider * by - enoki::floor(divider * by)) / divider;
                isBrick = (bz > mortarH) && (by > mortarD) && (bx > mortarW);
                break;
            }
        case MasonryBond::Herringbone:
            {
                const FloatP prop(proportion_), invprop(invProportion_);
                iy = enoki::floor(prop * py);
                const FloatP ppx = px + iy * invprop;
                ix = enoki::floor(ppx);
                bx = FloatP(.5f) * ppx - enoki::floor(ppx * FloatP(.5f));
                bx *= FloatP(2.f);
                by = prop * py - enoki::floor(prop * py);
                by *= invprop;
                // Shared body for both bx>1+invprop and bx>1 branches.
                const FloatP bx1 = prop * (bx - FloatP(1.f));
                const FloatP iy1 = iy - enoki::floor(bx1 - FloatP(1.f));
                const FloatP bx2 = (bx1 - enoki::floor(bx1)) * invprop;
                const MaskP condA = bx > (FloatP(1.f) + invprop);
                const MaskP condB = (bx > FloatP(1.f)) && !condA;
                const MaskP any = condA || condB;
                bx = select(any, bx2, bx);
                iy = select(any, iy1, iy);
                by = select(condA, FloatP(1.f), by);
                isBrick = (by > mortarH) && (bx > mortarW);
                break;
            }
        case MasonryBond::Basket:
            {
                const FloatP invprop(invProportion_);
                ix = enoki::floor(px);
                iy = enoki::floor(py);
                bx = px - ix;
                by = py - iy;
                ix += iy - FloatP(2.f) * enoki::floor(FloatP(.5f) * iy);
                const MaskP split
                    = (ix - FloatP(2.f) * enoki::floor(FloatP(.5f) * ix))
                      < FloatP(1.f);
                const FloatP bxS = enoki::fmod(bx, invprop);
                const FloatP ixS
                    = enoki::floor(FloatP(proportion_) * px) * invprop;
                const FloatP byS = enoki::fmod(by, invprop);
                const FloatP iyS
                    = enoki::floor(FloatP(proportion_) * py) * invprop;
                bx = select(split, bxS, bx);
                ix = select(split, ixS, ix);
                by = select(split, by, byS);
                iy = select(split, iy, iyS);
                isBrick = (by > mortarD) && (bx > mortarW);
                break;
            }
        }
    return { isBrick, Point3fP(ix, iy, iz) };
}

// =========================================================================
// Float
// =========================================================================

FloatP
BrickFloatTexture::Evaluate(const DifferentialGeometryP &dg,
                            const SpectrumWavelengthsP &sw, MaskP active) const
{
    const Point3fP P = map_.Map(dg, active);
    const FloatP offs(BRICK_EPSILON + mortarSize_);
    const Point3fP bP(P.x() + offs, P.y() + offs, P.z() + offs);
    const BondResult r = EvalBond(bP);

    // tex3 is evaluated at a DG whose position is the brick index.
    DifferentialGeometryP dgBrick = dg;
    dgBrick.p = r.brickIndex;
    const FloatP brick = tex1_->Evaluate(dg, sw, active)
                         * tex3_->Evaluate(dgBrick, sw, active);
    const FloatP mortar = tex2_->Evaluate(dg, sw, active);
    return select(r.isBrick, brick, mortar);
}

void
BrickFloatTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                          FloatP *dv) const
{
    // Legacy uses a generic finite difference; match the noise textures.
    GenericBumpDuv([&](const DifferentialGeometryP &d)
                       { return Evaluate(d, SpectrumWavelengthsP()); }, dg, du,
                   dv);
}

std::shared_ptr<FloatTexture>
BrickFloatTexture::CreateFloatTexture(const PluginContext &ctx)
{
    const ParamSet &p = ctx.Params();
    float run = p.FindOneFloat("brickrun", 0.75f);
    float offX = 0.f, offY = 0.f, offZ = 0.f;
    const MasonryBond bond
        = BondFromString(p.FindOneString("brickbond", std::string("running")),
                         run, offX, offY, offZ);

    auto tex1 = getFloatTex(ctx, "bricktex", 1.f);
    auto tex2 = getFloatTex(ctx, "mortartex", 0.2f);
    auto tex3 = getFloatTex(ctx, "brickmodtex", 1.f);

    auto brick = std::make_shared<BrickFloatTexture>(
        TextureMapping3D::FromParams(ctx.transform, p, ctx.geomXforms),
        std::move(tex1), std::move(tex2), std::move(tex3),
        p.FindOneFloat("brickwidth", 0.3f), p.FindOneFloat("brickheight", 0.1f),
        p.FindOneFloat("brickdepth", 0.15f),
        p.FindOneFloat("mortarsize", 0.01f), run, bond, offX, offY, offZ);
    return brick;
}

// =========================================================================
// Color
// =========================================================================

SWCSpectrumP
BrickColorTexture::Evaluate(const DifferentialGeometryP &dg,
                            const SpectrumWavelengthsP &sw, MaskP active) const
{
    const Point3fP P = map_.Map(dg, active);
    const FloatP offs(BRICK_EPSILON + mortarSize_);
    const Point3fP bP(P.x() + offs, P.y() + offs, P.z() + offs);
    const BondResult r = EvalBond(bP);

    DifferentialGeometryP dgBrick = dg;
    dgBrick.p = r.brickIndex;
    const SWCSpectrumP brick = tex1_->Evaluate(dg, sw, active)
                               * tex3_->Evaluate(dgBrick, sw, active);
    const SWCSpectrumP mortar = tex2_->Evaluate(dg, sw, active);
    return select(r.isBrick, brick, mortar);
}

void
BrickColorTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                          FloatP *dv) const
{
    GenericBumpDuv([&](const DifferentialGeometryP &d)
                       { return Evaluate(d, SpectrumWavelengthsP()); }, dg, du,
                   dv);
}

std::shared_ptr<ColorTexture>
BrickColorTexture::CreateColorTexture(const PluginContext &ctx)
{
    const ParamSet &p = ctx.Params();
    float run = p.FindOneFloat("brickrun", 0.75f);
    float offX = 0.f, offY = 0.f, offZ = 0.f;
    const MasonryBond bond
        = BondFromString(p.FindOneString("brickbond", std::string("running")),
                         run, offX, offY, offZ);

    auto tex1 = getColorTex(ctx, "bricktex", RGBColor(1.f));
    auto tex2 = getColorTex(ctx, "mortartex", RGBColor(0.2f));
    auto tex3 = getColorTex(ctx, "brickmodtex", RGBColor(1.f));

    auto brick = std::make_shared<BrickColorTexture>(
        TextureMapping3D::FromParams(ctx.transform, p, ctx.geomXforms),
        std::move(tex1), std::move(tex2), std::move(tex3),
        p.FindOneFloat("brickwidth", 0.3f), p.FindOneFloat("brickheight", 0.1f),
        p.FindOneFloat("brickdepth", 0.15f),
        p.FindOneFloat("mortarsize", 0.01f), run, bond, offX, offY, offZ);
    return brick;
}

LUX2_REGISTER_FLOAT_TEXTURE(BrickFloatTexture, "brick");
LUX2_REGISTER_COLOR_TEXTURE(BrickColorTexture, "brick");

} // namespace lux2
