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

#ifndef LUX2_VOLUMEFIELD_H
#define LUX2_VOLUMEFIELD_H

#include "core/math/vecp.h"
#include "core/math/geometry.h"
#include "core/math/bbox.h"
#include "core/math/math.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <vector>

namespace lux2
{

// ---------------------------------------------------------------------------
// MajorantGrid
// ---------------------------------------------------------------------------

// A 3D grid of maximum density values.
struct MajorantGrid
{
    int nx = 0, ny = 0, nz = 0;
    std::vector<float> maxDensity; // [z*ny*nx + y*nx + x], z-slowest

    // World space bounding box of the field.
    BBox bound;

    // Cell size in each axis.
    Vector3f cellSize;
    Vector3f invCellSize; // 1/cellSize

    bool
    IsValid() const
    {
        return nx > 0 && ny > 0 && nz > 0;
    }

    float
    Get(int x, int y, int z) const
    {
        return maxDensity[z * ny * nx + y * nx + x];
    }

    // Global maximum across all cells.
    float
    GlobalMax() const
    {
        if (maxDensity.empty())
            return 0.f;
        return *std::max_element(maxDensity.begin(), maxDensity.end());
    }
};

// ---------------------------------------------------------------------------
// MajorantDDA
// ---------------------------------------------------------------------------

// Stateful traversal structure.
template <typename Value> struct MajorantDDAT
{
    using Int32P = enoki::int32_array_t<Value>;
    using FloatP = Value;
    using MaskP = enoki::mask_t<Value>;

    // Current voxel indices per lane.
    Int32P ix, iy, iz;

    // Step direction (+1 or -1) per axis.
    Int32P stepX, stepY, stepZ;

    // Distance to next cell boundary along each axis.
    FloatP tMaxX, tMaxY, tMaxZ;

    // Distance to traverse one full cell along each axis.
    FloatP tDeltaX, tDeltaY, tDeltaZ;

    // Current cell's majorant.
    FloatP majorant;

    // Ray parameter where the ray leaves the grid box.
    FloatP tExit;

    // True while the lane is still inside the grid.
    MaskP inside;

    ENOKI_STRUCT(MajorantDDAT, ix, iy, iz, stepX, stepY, stepZ, tMaxX, tMaxY,
                 tMaxZ, tDeltaX, tDeltaY, tDeltaZ, majorant, tExit, inside)

    // Advance to the next cell along the dominant axis.
    void
    Advance(const MajorantGrid &grid, MaskP active)
    {
        const MaskP x = active && tMaxX <= tMaxY && tMaxX <= tMaxZ;
        const MaskP y = active && !x && tMaxY <= tMaxZ;
        const MaskP z = active && !x && !y;
        enoki::masked(ix, x) += stepX;
        enoki::masked(tMaxX, x) += tDeltaX;
        enoki::masked(iy, y) += stepY;
        enoki::masked(tMaxY, y) += tDeltaY;
        enoki::masked(iz, z) += stepZ;
        enoki::masked(tMaxZ, z) += tDeltaZ;
        inside = inside && MaskP(ix >= 0 && ix < grid.nx)
                 && MaskP(iy >= 0 && iy < grid.ny)
                 && MaskP(iz >= 0 && iz < grid.nz);
    }
};

using MajorantDDA = MajorantDDAT<FloatP>;

// Initialize a DDA for a ray segment in field space.
void DDAInit(MajorantDDA &dda, const MajorantGrid &grid, const Point3fP &p0,
             const Vector3fP &d, const FloatP &tStart, MaskP active);


// ---------------------------------------------------------------------------
// VolumeField abstract interface
// ---------------------------------------------------------------------------

class VolumeField
{
  public:
    virtual ~VolumeField() = default;

    // Evaluate the scalar density at a fieldspace point.
    virtual FloatP Eval(const Point3fP &pField, MaskP active) const = 0;

    // Global upper bound on density.
    virtual float Max() const = 0;

    // Build a majorant grid at the given resolution.
    virtual void BuildMajorantGrid(MajorantGrid &grid, int res) const = 0;
};

// ---------------------------------------------------------------------------
// ConstantField
// ---------------------------------------------------------------------------

class ConstantField : public VolumeField
{
  public:
    explicit ConstantField(float value) : value_(value) {}

    FloatP
    Eval(const Point3fP &, MaskP) const override
    {
        return FloatP(value_);
    }
    float
    Max() const override
    {
        return value_;
    }

    void
    BuildMajorantGrid(MajorantGrid &grid, int res) const override
    {
        grid.nx = grid.ny = grid.nz = 1;
        grid.maxDensity.assign(1, value_);
        grid.bound = BBox(Point3f(-1.f), Point3f(1.f));
        grid.cellSize = grid.bound.Diagonal();
        grid.invCellSize
            = Vector3f(1.f / grid.cellSize.x(), 1.f / grid.cellSize.y(),
                       1.f / grid.cellSize.z());
    }

  private:
    float value_;
};

// ---------------------------------------------------------------------------
// ExponentialField
// ---------------------------------------------------------------------------

// Operates in fieldspace.
class ExponentialField : public VolumeField
{
  public:
    ExponentialField(float scale, float decay, const Point3f &base,
                     const Vector3f &dir, const BBox &extent)
        : scale_(scale), decay_(decay), base_(base),
          dir_(enoki::normalize(dir)), extent_(extent)
    {
        // Max density is at the lowest point along dir within extent.
        float minH = std::numeric_limits<float>::infinity();
        for (int i = 0; i < 8; ++i)
            {
                Point3f c((i & 1) ? extent_.pMax.x() : extent_.pMin.x(),
                          (i & 2) ? extent_.pMax.y() : extent_.pMin.y(),
                          (i & 4) ? extent_.pMax.z() : extent_.pMin.z());
                float h = dot(c - base_, dir_);
                minH = std::min(minH, h);
            }
        maxDensity_ = scale_ * std::exp(-decay_ * minH);
    }

    FloatP
    Eval(const Point3fP &pField, MaskP active) const override
    {
        Vector3fP dp = pField - Point3fP(base_);
        FloatP h = dot(dp, Vector3fP(dir_));
        FloatP d = scale_ * enoki::exp(-decay_ * h);
        // Zero outside extent.
        MaskP inExtent = all(pField >= Point3fP(extent_.pMin)
                             && pField <= Point3fP(extent_.pMax));
        return select(active && inExtent, d, FloatP(0.f));
    }

    float
    Max() const override
    {
        return maxDensity_;
    }

    void BuildMajorantGrid(MajorantGrid &grid, int res) const override;

  private:
    float scale_, decay_;
    Point3f base_;
    Vector3f dir_;
    BBox extent_;
    float maxDensity_;
};

// ---------------------------------------------------------------------------
// GridField
// ---------------------------------------------------------------------------

// Volumegrid density evaluation:
class GridField : public VolumeField
{
  public:
    enum WrapMode
    {
        WRAP_REPEAT,
        WRAP_BLACK,
        WRAP_WHITE,
        WRAP_CLAMP
    };

    GridField(int nx, int ny, int nz, const float *data, const BBox &extent,
              WrapMode wrap = WRAP_BLACK)
        : nx_(nx), ny_(ny), nz_(nz), extent_(extent), wrap_(wrap)
    {
        density_.assign(data, data + nx * ny * nz);
        // Compute global max for the majorant bound.
        maxVal_ = 0.f;
        for (float v : density_)
            maxVal_ = std::max(maxVal_, v);
    }

    FloatP Eval(const Point3fP &pField, MaskP active) const override;
    float
    Max() const override
    {
        return maxVal_;
    }

    void BuildMajorantGrid(MajorantGrid &grid, int res) const override;

    int
    Nx() const
    {
        return nx_;
    }
    int
    Ny() const
    {
        return ny_;
    }
    int
    Nz() const
    {
        return nz_;
    }
    const std::vector<float> &
    Data() const
    {
        return density_;
    }
    const BBox &
    Extent() const
    {
        return extent_;
    }
    WrapMode
    Wrap() const
    {
        return wrap_;
    }

  private:
    float
    D(int x, int y, int z) const
    {
        x = enoki::clamp(x, 0, nx_ - 1);
        y = enoki::clamp(y, 0, ny_ - 1);
        z = enoki::clamp(z, 0, nz_ - 1);
        return density_[z * nx_ * ny_ + y * nx_ + x];
    }

    int nx_, ny_, nz_;
    std::vector<float> density_;
    BBox extent_;
    WrapMode wrap_;
    float maxVal_ = 0.f;
};

} // namespace lux2

// ---------------------------------------------------------------------------
// Enoki struct support.
// ---------------------------------------------------------------------------
ENOKI_STRUCT_SUPPORT(lux2::MajorantDDAT, ix, iy, iz, stepX, stepY, stepZ, tMaxX,
                     tMaxY, tMaxZ, tDeltaX, tDeltaY, tDeltaZ, majorant, tExit,
                     inside)

#endif // LUX2_VOLUMEFIELD_H
