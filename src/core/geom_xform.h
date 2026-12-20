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
#include "core/memory/huge_alloc.h"

#include <cstddef>
#include <cstdint>

namespace lux2
{
    // Table of geometry object space transforms.
    class GeomXformTable
    {
    public:
        static constexpr std::uint32_t STRIDE = 32; // words per record

        // (meshCount + 1) records.
        void Resize(std::size_t meshCount);

        // meshIndex == Embree geomID == index into desc.meshes.
        void Set(std::size_t meshIndex, const Transform &L2W);

        std::size_t Records() const { return m_records; }

        // 64-byte aligned base pointer for LoadRecords.
        const std::uint32_t *Words() const { return m_words.data(); }

        // p_obj = inv(L2W[slot]) * p, per lane.
        Point3fP ToObject(const UInt32P &slot, const Point3fP &p,
                          const MaskP &active) const;

    private:
        // HugeVector guarantees a 64-byte aligned base.
        HugeVector<std::uint32_t> m_words;
        std::size_t m_records = 1;
    };

} // namespace lux2

#endif // LUX2_CORE_GEOM_XFORM_H
