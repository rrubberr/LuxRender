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

#include "core/volumefield.h"

#include <enoki/array.h>

#include <cassert>

namespace lux2
{
    // ---------------------------------------------------------------------------
    // Majorant DDA
    // ---------------------------------------------------------------------------

    void DDAInit(MajorantDDA &dda, const MajorantGrid &grid,
                 const Point3fP &p0, const Vector3fP &d,
                 const FloatP &tStart, MaskP active)
    {
        // Amanatides-Woo voxel walk seeded at p0 + d*tStart.
        auto axis = [&](const FloatP &oa, const FloatP &da, float lo, float size,
                        int n, Int32P &i, Int32P &step, FloatP &tMax,
                        FloatP &tDelta)
        {
            const MaskP par = enoki::eq(da, 0.f), fwd = da >= 0.f;
            const FloatP inf(INF_F);
            i = enoki::clamp(
                enoki::floor2int<Int32P>((oa + da * tStart - lo) / size), 0,
                n - 1);
            step = enoki::select(fwd, Int32P(1), Int32P(-1));
            const FloatP edge =
                lo + size * FloatP(i + enoki::select(fwd, Int32P(1), Int32P(0)));
            tMax = enoki::select(par, inf, (edge - oa) / da);
            tDelta = enoki::select(par, inf, FloatP(size) / enoki::abs(da));
        };
        axis(p0.x(), d.x(), grid.bound.pMin.x(), grid.cellSize.x(), grid.nx,
             dda.ix, dda.stepX, dda.tMaxX, dda.tDeltaX);
        axis(p0.y(), d.y(), grid.bound.pMin.y(), grid.cellSize.y(), grid.ny,
             dda.iy, dda.stepY, dda.tMaxY, dda.tDeltaY);
        axis(p0.z(), d.z(), grid.bound.pMin.z(), grid.cellSize.z(), grid.nz,
             dda.iz, dda.stepZ, dda.tMaxZ, dda.tDeltaZ);
        dda.inside = active;
    }

    FloatP GridField::Eval(const Point3fP &pField, MaskP active) const
    {
        // Legacy densitygrid filtering.
        const FloatP ux = pField.x();
        const FloatP uy = pField.y();
        const FloatP uz = pField.z();

        auto axis = [&](const FloatP &u, int n, Int32P &i0, Int32P &i1,
                        FloatP &f)
        {
            const FloatP q =
                (m_wrap == WRAP_CLAMP ? enoki::clamp(u, 0.f, 1.f) : u) *
                float(n);
            Int32P v = enoki::floor2int<Int32P>(q);
            if (m_wrap == WRAP_CLAMP)
                v = enoki::min(v, Int32P(n - 1));
            f = q - FloatP(v);
            if (m_wrap == WRAP_REPEAT)
            {
                v = v % Int32P(n);
                v = enoki::select(v < Int32P(0), v + Int32P(n), v);
            }
            i0 = enoki::clamp(v, 0, n - 1);
            i1 = enoki::clamp(v + Int32P(1), 0, n - 1);
        };

        Int32P x0, x1, y0, y1, z0, z1;
        FloatP fx, fy, fz;
        axis(ux, m_nx, x0, x1, fx);
        axis(uy, m_ny, y0, y1, fy);
        axis(uz, m_nz, z0, z1, fz);

        auto at = [&](const Int32P &x, const Int32P &y, const Int32P &z)
        { return enoki::gather<FloatP>(m_density.data(),
                                       UInt32P((z * m_ny + y) * m_nx + x),
                                       active); };
        auto mix = [](const FloatP &a, const FloatP &b, const FloatP &t)
        { return a + (b - a) * t; };

        FloatP r = mix(
            mix(mix(at(x0, y0, z0), at(x1, y0, z0), fx),
                mix(at(x0, y1, z0), at(x1, y1, z0), fx), fy),
            mix(mix(at(x0, y0, z1), at(x1, y0, z1), fx),
                mix(at(x0, y1, z1), at(x1, y1, z1), fx), fy),
            fz);

        if (m_wrap == WRAP_BLACK || m_wrap == WRAP_WHITE)
        {
            const MaskP in = ux >= 0.f && ux < 1.f && uy >= 0.f &&
                             uy < 1.f && uz >= 0.f && uz < 1.f;
            r = enoki::select(in, r, FloatP(m_wrap == WRAP_WHITE ? 1.f : 0.f));
        }
        return enoki::select(active, r, FloatP(0.f));
    }

    void GridField::BuildMajorantGrid(MajorantGrid &grid, int res) const
    {
        // Conservative cell maximum for filtering (black/clamp).
        grid.nx = std::min(res, m_nx);
        grid.ny = std::min(res, m_ny);
        grid.nz = std::min(res, m_nz);
        grid.bound = m_extent;
        const Vector3f d = m_extent.Diagonal();
        grid.cellSize = Vector3f(d.x() / grid.nx, d.y() / grid.ny,
                                 d.z() / grid.nz);
        grid.invCellSize = Vector3f(1.f / grid.cellSize.x(),
                                    1.f / grid.cellSize.y(),
                                    1.f / grid.cellSize.z());
        grid.maxDensity.assign(std::size_t(grid.nx) * grid.ny * grid.nz, 0.f);

        auto range = [](int c, int cells, int n, int &lo, int &hi)
        {
            const float e = 1e-4f;
            lo = std::clamp(int(std::floor(float(c) / cells * n - e)), 0,
                            n - 1);
            hi = std::clamp(int(std::floor(float(c + 1) / cells * n + e)) + 1,
                            0, n - 1);
        };
        for (int z = 0; z < grid.nz; ++z)
            for (int y = 0; y < grid.ny; ++y)
                for (int x = 0; x < grid.nx; ++x)
                {
                    int x0, x1, y0, y1, z0, z1;
                    range(x, grid.nx, m_nx, x0, x1);
                    range(y, grid.ny, m_ny, y0, y1);
                    range(z, grid.nz, m_nz, z0, z1);
                    float m = 0.f;
                    for (int k = z0; k <= z1; ++k)
                        for (int j = y0; j <= y1; ++j)
                            for (int i = x0; i <= x1; ++i)
                                m = std::max(m, D(i, j, k));
                    grid.maxDensity[(z * grid.ny + y) * grid.nx + x] = m;
                }
    }

    // ---------------------------------------------------------------------------
    // ExponentialField
    // ---------------------------------------------------------------------------

    void ExponentialField::BuildMajorantGrid(MajorantGrid &grid, int res) const
    {
        // Defer to a single global max cell.
        static_cast<void>(res);
        grid.nx = grid.ny = grid.nz = 1;
        grid.maxDensity.assign(1, m_maxDensity);
        grid.bound = m_extent;
        const Vector3f diag = m_extent.Diagonal();
        grid.cellSize = diag;
        grid.invCellSize = Vector3f(
            diag.x() > 0.f ? 1.f / diag.x() : 0.f,
            diag.y() > 0.f ? 1.f / diag.y() : 0.f,
            diag.z() > 0.f ? 1.f / diag.z() : 0.f);
    }

} // namespace lux2
