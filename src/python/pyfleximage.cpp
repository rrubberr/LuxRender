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

#include "python/pyfleximage.h"

namespace pylux
{
    namespace py = pybind11;

    // Tonemap kernel ids.
    enum TonemapKernel
    {
        TMK_REINHARD = 0,
        TMK_LINEAR = 1,
        TMK_CONTRAST = 2,
        TMK_MAXWHITE = 3,
        TMK_AUTOLINEAR = 4,
        TMK_FALSECOLORS = 5
    };

    void export_FlexImageFilm(py::module_ &m)
    {
        py::enum_<TonemapKernel>(m, "TonemapKernels", "Available tonemap kernel types")
            .value("Reinhard", TMK_REINHARD)
            .value("Linear", TMK_LINEAR)
            .value("Contrast", TMK_CONTRAST)
            .value("MaxWhite", TMK_MAXWHITE)
            .value("AutoLinear", TMK_AUTOLINEAR)
            .value("FalseColors", TMK_FALSECOLORS)
            .export_values();
    }

} // namespace pylux
