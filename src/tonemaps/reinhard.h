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

#ifndef LUX2_TONEMAPS_REINHARD_H
#define LUX2_TONEMAPS_REINHARD_H

#include "core/tonemap.h"

namespace lux2
{
    // Reinhard tonemap.
    class ReinhardOp : public ToneMap
    {
    public:
        ReinhardOp(float preScale, float postScale, float burn)
            : m_preScale(preScale), m_postScale(postScale), m_burn(burn)
        {
        }
        virtual ~ReinhardOp() {}

        virtual void Map(std::vector<XYZColor> &xyz,
                         int xRes, int yRes, float maxDisplayY) const;

        static std::unique_ptr<ToneMap> CreateToneMap(const ParamSet &ps);

    private:
        const float m_preScale, m_postScale, m_burn;
    };
} // namespace lux2

#endif // LUX2_TONEMAPS_REINHARD_H
