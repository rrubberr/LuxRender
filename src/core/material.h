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

#ifndef LUX2_MATERIAL_H
#define LUX2_MATERIAL_H

#include "core/bsdf.h"
#include "core/bsdf_type.h"

#include <unordered_map>

namespace lux2
{
    class Material;

    // Maps a Material instance to its BsdfPtrTable index.
    class MaterialIdMap
    {
    public:
        void Insert(const Material *m, uint32_t id) { m_map[m] = id; }

        uint32_t Find(const Material *m) const
        {
            auto it = m_map.find(m);
            return it != m_map.end() ? it->second : LUX2_INVALID_MATID;
        }

    private:
        std::unordered_map<const Material *, uint32_t> m_map;
    };

    // Abstract material.
    class Material
    {
    public:
        virtual ~Material() = default;

        // Union of lobe types this BSDF can produce.
        virtual uint32_t flags() const = 0;

        // Return the BSDF to use at a shading point.
        virtual const BSDF *GetBSDF(const DifferentialGeometryP &dg) const = 0;
    };

} // namespace lux2

#endif // LUX2_MATERIAL_H
