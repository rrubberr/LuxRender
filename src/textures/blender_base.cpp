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

#include "textures/blender_base.h"

#include "core/error.h"
#include "core/math/math.h"

#include <enoki/array.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <utility>

namespace lux2
{
namespace
{

// Default `delta` that legacy's bump code passed to GetDuv.
constexpr float kBumpDelta = 0.001f;

// The first entry is the default.
int
Lookup(std::initializer_list<std::pair<const char *, int>> table,
       const char *what, const std::string &name)
{
    for (const auto &entry : table)
        if (name == entry.first)
            return entry.second;
    if (!name.empty())
        LOG(LUX_ERROR, LUX_BADTOKEN)
            << "Unknown " << what << " '" << name << "'";
    return table.begin()->second;
}
} // namespace

FloatP
BlenderTexture3D::GetF(const Point3fP &p, MaskP active) const
{
    alignas(64) float x[PACKET_WIDTH], y[PACKET_WIDTH], z[PACKET_WIDTH],
        on[PACKET_WIDTH], f[PACKET_WIDTH];
    enoki::store_unaligned(x, FloatP(p.x()));
    enoki::store_unaligned(y, FloatP(p.y()));
    enoki::store_unaligned(z, FloatP(p.z()));
    enoki::store_unaligned(on, select(active, FloatP(1.f), FloatP(0.f)));

    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            f[i] = 0.f;
            // Skipping dead lanes keeps NaNs out of the float to int casts.
            if (on[i] == 0.f || !std::isfinite(x[i]) || !std::isfinite(y[i])
                || !std::isfinite(z[i]))
                continue;

            const float texvec[3] = { x[i], y[i], z[i] };
            blender::TexResult res;
            if (blender::multitex(tex_, texvec, &res) & blender::TEX_RGB)
                // Legacy intensity weights.
                f[i] = std::min(
                    0.35f * res.tr + 0.45f * res.tg + 0.2f * res.tb, 1.f);
            else
                f[i] = res.tin;
        }
    return enoki::load_unaligned<FloatP>(f);
}

FloatP
BlenderTexture3D::Evaluate(const DifferentialGeometryP &dg,
                           const SpectrumWavelengthsP &sw, MaskP active) const
{
    const Point3fP p = map_.Map(dg, active);
    const FloatP t1 = tex1_->Evaluate(dg, sw, active);
    const FloatP t2 = tex2_->Evaluate(dg, sw, active);
    const FloatP f = GetF(p, active);
    // Legacy luxrays::Lerp(f, t1, t2): f is not clamped here.
    return enoki::lerp(t1, t2, f);
}

void
BlenderTexture3D::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                         FloatP *dv) const
{
    const MaskP all(true);
    const Point3fP p = map_.Map(dg, all);
    const FloatP a = GetF(p, all);

    SpectrumWavelengthsP refSw;
    refSw.FromWavelength(FloatP(550.f));
    const FloatP e
        = tex2_->Evaluate(dg, refSw) - tex1_->Evaluate(dg, refSw);

    FloatP du1, dv1, du2, dv2;
    tex1_->GetDuv(dg, &du1, &dv1);
    tex2_->GetDuv(dg, &du2, &dv2);

    // Legacy quirk: the mapped point is offset by the world space dp_du, not
    // by its image under the mapping.
    const FloatP duLen = enoki::sqrt(dot(dg.dp_du, dg.dp_du));
    const FloatP uu = FloatP(kBumpDelta) / max(duLen, FloatP(EPS_DENOM));
    Point3fP pu = p;
    pu.x() += uu * dg.dp_du.x();
    pu.y() += uu * dg.dp_du.y();
    pu.z() += uu * dg.dp_du.z();
    const FloatP dau = (GetF(pu, all) - a) / uu;

    const FloatP dvLen = enoki::sqrt(dot(dg.dp_dv, dg.dp_dv));
    const FloatP vv = FloatP(kBumpDelta) / max(dvLen, FloatP(EPS_DENOM));
    Point3fP pv = p;
    pv.x() += vv * dg.dp_dv.x();
    pv.y() += vv * dg.dp_dv.y();
    pv.z() += vv * dg.dp_dv.z();
    const FloatP dav = (GetF(pv, all) - a) / vv;

    // Legacy Lerp(a, du1, du2), as in mix.cpp.
    *du = enoki::lerp(du1, du2, a) + dau * e;
    *dv = enoki::lerp(dv1, dv2, a) + dav * e;
}

blender::Tex
BlenderTexture3D::InitTex(const PluginContext &ctx, blender::TexType type)
{
    blender::Tex tex;
    tex.type = type;
    tex.bright = ctx.Params().FindOneFloat("bright", 1.f);
    tex.contrast = ctx.Params().FindOneFloat("contrast", 1.f);
    return tex;
}

int
BlenderTexture3D::GetBlendType(const std::string &name)
{
    using namespace blender;
    return Lookup({ { "lin", TEX_LIN }, { "quad", TEX_QUAD },
                    { "ease", TEX_EASE }, { "diag", TEX_DIAG },
                    { "sphere", TEX_SPHERE }, { "halo", TEX_HALO },
                    { "radial", TEX_RAD } },
                  "blend type", name);
}

int
BlenderTexture3D::GetCloudType(const std::string &name)
{
    using namespace blender;
    return Lookup({ { "default", TEX_DEFAULT }, { "color", TEX_COLOR } },
                  "cloud type", name);
}

int
BlenderTexture3D::GetMarbleType(const std::string &name)
{
    using namespace blender;
    return Lookup({ { "soft", TEX_SOFT }, { "sharp", TEX_SHARP },
                    { "sharper", TEX_SHARPER } },
                  "marble type", name);
}

int
BlenderTexture3D::GetMusgraveType(const std::string &name)
{
    using namespace blender;
    return Lookup({ { "multifractal", TEX_MULTIFRACTAL },
                    { "ridged_multifractal", TEX_RIDGED_MULTIFRACTAL },
                    { "hybrid_multifractal", TEX_HYBRID_MULTIFRACTAL },
                    { "hetero_terrain", TEX_HETERO_TERRAIN },
                    { "fbm", TEX_FBM } },
                  "musgrave type", name);
}

int
BlenderTexture3D::GetStucciType(const std::string &name)
{
    using namespace blender;
    return Lookup({ { "plastic", TEX_PLASTIC }, { "wall_in", TEX_WALL_IN },
                    { "wall_out", TEX_WALL_OUT } },
                  "stucci type", name);
}

int
BlenderTexture3D::GetVoronoiType(const std::string &name)
{
    using namespace blender;
    return Lookup({ { "actual_distance", ACTUAL_DISTANCE },
                    { "distance_squared", DISTANCE_SQUARED },
                    { "manhattan", MANHATTAN }, { "chebychev", CHEBYCHEV },
                    { "minkovsky_half", MINKOWSKI_HALF },
                    { "minkovsky_four", MINKOWSKI_FOUR },
                    { "minkovsky", MINKOWSKI } },
                  "voronoi distance", name);
}

int
BlenderTexture3D::GetWoodType(const std::string &name)
{
    using namespace blender;
    return Lookup({ { "bands", BANDS }, { "rings", RINGS },
                    { "bandnoise", BANDNOISE }, { "ringnoise", RINGNOISE } },
                  "wood type", name);
}

int
BlenderTexture3D::GetNoiseType(const std::string &name)
{
    using namespace blender;
    return Lookup({ { "soft_noise", TEX_NOISESOFT },
                    { "hard_noise", TEX_NOISEPERL } },
                  "noise type", name);
}

int
BlenderTexture3D::GetNoiseBasis(const std::string &name)
{
    using namespace blender;
    return Lookup({ { "blender_original", BLENDER_ORIGINAL },
                    { "original_perlin", ORIGINAL_PERLIN },
                    { "improved_perlin", IMPROVED_PERLIN },
                    { "voronoi_f1", VORONOI_F1 },
                    { "voronoi_f2", VORONOI_F2 },
                    { "voronoi_f3", VORONOI_F3 },
                    { "voronoi_f4", VORONOI_F4 },
                    { "voronoi_f2_f1", VORONOI_F2_F1 },
                    { "voronoi_crackle", VORONOI_CRACKLE },
                    { "cell_noise", CELL_NOISE } },
                  "noise basis", name);
}

int
BlenderTexture3D::GetNoiseShape(const std::string &name)
{
    using namespace blender;
    return Lookup({ { "sin", TEX_SIN }, { "saw", TEX_SAW }, { "tri", TEX_TRI } },
                  "noise shape", name);
}

} // namespace lux2
