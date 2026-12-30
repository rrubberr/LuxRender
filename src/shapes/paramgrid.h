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

#ifndef LUX2_SHAPE_PARAMGRID_H
#define LUX2_SHAPE_PARAMGRID_H

#include "core/shape.h"
#include "core/math/bbox.h"
#include "core/math/math.h"
#include "core/math/transform.h"

#include <enoki/array.h>

#include <cmath>
#include <cstddef>
#include <vector>

namespace lux2
{

// Object space sample of a parametric surface.
struct GridVertex
{
    Point3f p;
    Normal3f n;
    UV uv;
};

inline float
GridLerp(float a, float b, float t)
{
    return a * (1.f - t) + b * t; // exact at t == 0 and t == 1
}

inline bool
IsFullTurn(float radians)
{
    return radians >= enoki::deg_to_rad(360.f) - 1e-5f;
}

inline bool
SamePoint(const Point3f &a, const Point3f &b)
{
    return a.x() == b.x() && a.y() == b.y() && a.z() == b.z();
}

// nu and nv are vertex counts. dPds x dPdt must point along the normal.
// wrapU / wrapV reuse the first column / row positions for the last.
template <typename Eval>
void
TessellateGrid(const Transform &toWorld, int nu, int nv, bool wrapU, bool wrapV,
               const Eval &eval, std::vector<TriangleDesc> &out)
{
    std::vector<GridVertex> g(static_cast<size_t>(nu) * nv);
    auto VERT = [nu](int u, int v) { return static_cast<size_t>(v) * nu + u; };

    for (int v = 0; v < nv; ++v)
        for (int u = 0; u < nu; ++u)
            g[VERT(u, v)]
                = eval(static_cast<float>(u) / static_cast<float>(nu - 1),
                       static_cast<float>(v) / static_cast<float>(nv - 1));

    if (wrapU)
        for (int v = 0; v < nv; ++v)
            g[VERT(nu - 1, v)].p = g[VERT(0, v)].p;
    if (wrapV)
        for (int u = 0; u < nu; ++u)
            g[VERT(u, nv - 1)].p = g[VERT(u, 0)].p;

    auto emit = [&](size_t i, size_t j, size_t k)
        {
            // Skip the zero area triangles found at poles and apexes.
            if (SamePoint(g[i].p, g[j].p) || SamePoint(g[j].p, g[k].p)
                || SamePoint(g[k].p, g[i].p))
                return;
            TriangleDesc t;
            t.v0 = toWorld * g[i].p;
            t.v1 = toWorld * g[j].p;
            t.v2 = toWorld * g[k].p;
            t.n0 = toWorld * g[i].n;
            t.n1 = toWorld * g[j].n;
            t.n2 = toWorld * g[k].n;
            t.uv0 = g[i].uv;
            t.uv1 = g[j].uv;
            t.uv2 = g[k].uv;
            out.push_back(t);
        };

    for (int v = 0; v < nv - 1; ++v)
        for (int u = 0; u < nu - 1; ++u)
            {
                const size_t a = VERT(u, v), b = VERT(u + 1, v),
                             c = VERT(u + 1, v + 1), d = VERT(u, v + 1);
                emit(a, b, c);
                emit(a, c, d);
            }
}

// World space bound of an object space box.
inline BBox
TransformBound(const Transform &toWorld, const Point3f &lo, const Point3f &hi)
{
    BBox wb;
    for (int i = 0; i < 8; ++i)
        {
            const Point3f c((i & 1) ? hi.x() : lo.x(),
                            (i & 2) ? hi.y() : lo.y(),
                            (i & 4) ? hi.z() : lo.z());
            wb = Union(wb, toWorld * c);
        }
    return wb;
}

} // namespace lux2

#endif // LUX2_SHAPE_PARAMGRID_H
