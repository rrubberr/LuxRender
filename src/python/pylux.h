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

// Pybind11 bindings for the LuxRender2 C API.

#ifndef LUX2_PYTHON_PYLUX_H
#define LUX2_PYTHON_PYLUX_H

#include <pybind11/pybind11.h>

namespace pylux
{
    // Each exporter adds its portion of the module surface.
    void export_Context(pybind11::module_ &m);
    void export_Dynload(pybind11::module_ &m);
    void export_FlexImageFilm(pybind11::module_ &m);
} // namespace pylux

#endif // LUX2_PYTHON_PYLUX_H
