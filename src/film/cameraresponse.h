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

#ifndef LUX2_FILM_CAMERARESPONSE_H
#define LUX2_FILM_CAMERARESPONSE_H

#include "core/color/spectrum.h"

#include <string>
#include <vector>

namespace lux2
{
    // Per channel irradiance->intensity transfer curve.
    class CameraResponse
    {
    public:
        explicit CameraResponse(const std::string &film);

        void Map(RGBColor &rgb) const;

        std::string filmName;
        bool validFile = false;

    private:
        float ApplyCrf(float point, const std::vector<float> &from,
                       const std::vector<float> &to) const;
        bool loadPreset();
        bool loadFile();

        bool color = false;
        std::vector<float> RedI;   // image irradiance
        std::vector<float> RedB;   // measured intensity
        std::vector<float> GreenI; // image irradiance
        std::vector<float> GreenB; // measured intensity
        std::vector<float> BlueI;  // image irradiance
        std::vector<float> BlueB;  // measured intensity
    };
} // namespace lux2

#endif // LUX2_FILM_CAMERARESPONSE_H
