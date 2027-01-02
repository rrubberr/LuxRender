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

#ifndef LUX2_CORE_GEOM_XFORM_H
#define LUX2_CORE_GEOM_XFORM_H

#include "core/math/geometry.h"
#include "core/math/transform.h"
#include "core/math/vecp.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace lux2
{
// STL allocator guaranteeing a 64 byte aligned base.
template <class T> struct AlignedAllocator
{
    using value_type = T;

    AlignedAllocator() = default;
    template <class U> AlignedAllocator(const AlignedAllocator<U> &) {}

    T *
    allocate(std::size_t n)
    {
        return static_cast<T *>(
            ::operator new(n * sizeof(T), std::align_val_t(64)));
    }
    void
    deallocate(T *p, std::size_t n) noexcept
    {
        ::operator delete(p, n * sizeof(T), std::align_val_t(64));
    }
    template <class U>
    bool
    operator==(const AlignedAllocator<U> &) const
    {
        return true;
    }
    template <class U>
    bool
    operator!=(const AlignedAllocator<U> &) const
    {
        return false;
    }
};

// Table of geometry object space transforms.
class GeomXformTable
{
  public:
    static constexpr std::uint32_t STRIDE = 32; // words per record

    GeomXformTable() { Resize(0); }

    // (meshCount + 1) records.
    void Resize(std::size_t meshCount);

    // meshIndex == Embree geomID == index into desc.meshes.
    void Set(std::size_t meshIndex, const Transform &L2W);

    std::size_t
    Records() const
    {
        return records_;
    }

    // 64-byte aligned base pointer for LoadRecords.
    const std::uint32_t *
    Words() const
    {
        return words_.data();
    }

    // p_obj = inv(L2W[slot]) * p, per lane.
    Point3fP ToObject(const UInt32P &slot, const Point3fP &p,
                      const MaskP &active) const;

    // Lift a prototype quantity to world.
    Point3fP LiftPoint(const UInt32P &slot, const Point3fP &p,
                       const MaskP &active) const;
    Normal3fP LiftNormal(const UInt32P &slot, const Normal3fP &n,
                         const MaskP &active) const;
    Vector3fP LiftVector(const UInt32P &slot, const Vector3fP &v,
                         const MaskP &active) const;

  private:
    // 64 byte aligned base for LoadRecords; small enough for normal pages.
    std::vector<std::uint32_t, AlignedAllocator<std::uint32_t>> words_;
    std::size_t records_ = 1;
};

} // namespace lux2

#endif // LUX2_CORE_GEOM_XFORM_H
