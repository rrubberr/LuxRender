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

// Pylux module entry point.

#include "python/pylux.h"
#include "python/pycontext.h"
#include "python/pydynload.h"
#include "python/pyfleximage.h"

#include "core/api.h"
#include "core/error.h"

namespace pylux
{
    namespace py = pybind11;

    // Defined in pycontext.cpp.
    void set_error_handler(PyObject *handler);
} // namespace pylux

namespace
{
    namespace py = pybind11;

    // Mirrors lux2::LuxSeverity so py::enum_ has a concrete enum type.
    enum LuxPySeverity
    {
        PY_LUX_SILENT = lux2::LUX_SILENT,
        PY_LUX_FATAL = lux2::LUX_FATAL,
        PY_LUX_SEVERE = lux2::LUX_SEVERE,
        PY_LUX_ERROR = lux2::LUX_ERROR,
        PY_LUX_WARNING = lux2::LUX_WARNING,
        PY_LUX_INFO = lux2::LUX_INFO
    };

    // Bridge luxErrorHandler to a Python callable.
    void pyErrorHandler(py::object handler)
    {
        if (!luxIsInitialized())
            luxInit();
        pylux::set_error_handler(handler.ptr());
    }

    void pyErrorFilter(int severity)
    {
        if (!luxIsInitialized())
            luxInit();
        luxErrorFilter(severity);
    }
} // namespace

PYBIND11_MODULE(pylux, m)
{
    namespace py = pylux::py;
    m.doc() = "LuxRender2 Python bindings (pybind11) for Blender integration.";

    m.def("version", &luxVersion, "Return the LuxRender version string.");

    // Error severity levels, matching lux2::LuxSeverity.
    py::enum_<LuxPySeverity>(m, "ErrorSeverity", "Log severity levels")
        .value("LUX_SILENT", PY_LUX_SILENT)
        .value("LUX_FATAL", PY_LUX_FATAL)
        .value("LUX_SEVERE", PY_LUX_SEVERE)
        .value("LUX_ERROR", PY_LUX_ERROR)
        .value("LUX_WARNING", PY_LUX_WARNING)
        .value("LUX_INFO", PY_LUX_INFO)
        .export_values();

    m.def("errorHandler", &pyErrorHandler, py::arg("function"),
          "Install a Python callable(code, severity, message) as the log sink.");
    m.def("errorFilter", &pyErrorFilter, py::arg("severity"),
          "Set the minimum severity reported to the error handler.");

    // Film component / parameter enums.
    py::enum_<luxComponent>(m, "Component")
        .value("LUX_FILM", LUX_FILM);

    py::enum_<luxComponentParameters>(m, "ComponentParameters")
        .value("LUX_FILM_TM_TONEMAPKERNEL", LUX_FILM_TM_TONEMAPKERNEL)
        .value("LUX_FILM_TM_REINHARD_PRESCALE", LUX_FILM_TM_REINHARD_PRESCALE)
        .value("LUX_FILM_TM_REINHARD_POSTSCALE", LUX_FILM_TM_REINHARD_POSTSCALE)
        .value("LUX_FILM_TM_REINHARD_BURN", LUX_FILM_TM_REINHARD_BURN)
        .value("LUX_FILM_TM_CONTRAST_YWA", LUX_FILM_TM_CONTRAST_YWA)
        .value("LUX_FILM_TM_LINEAR_SENSITIVITY", LUX_FILM_TM_LINEAR_SENSITIVITY)
        .value("LUX_FILM_TM_LINEAR_EXPOSURE", LUX_FILM_TM_LINEAR_EXPOSURE)
        .value("LUX_FILM_TM_LINEAR_FSTOP", LUX_FILM_TM_LINEAR_FSTOP)
        .value("LUX_FILM_TM_LINEAR_GAMMA", LUX_FILM_TM_LINEAR_GAMMA)
        .value("LUX_FILM_TORGB_X_WHITE", LUX_FILM_TORGB_X_WHITE)
        .value("LUX_FILM_TORGB_Y_WHITE", LUX_FILM_TORGB_Y_WHITE)
        .value("LUX_FILM_TORGB_X_RED", LUX_FILM_TORGB_X_RED)
        .value("LUX_FILM_TORGB_Y_RED", LUX_FILM_TORGB_Y_RED)
        .value("LUX_FILM_TORGB_X_GREEN", LUX_FILM_TORGB_X_GREEN)
        .value("LUX_FILM_TORGB_Y_GREEN", LUX_FILM_TORGB_Y_GREEN)
        .value("LUX_FILM_TORGB_X_BLUE", LUX_FILM_TORGB_X_BLUE)
        .value("LUX_FILM_TORGB_Y_BLUE", LUX_FILM_TORGB_Y_BLUE)
        .value("LUX_FILM_TORGB_GAMMA", LUX_FILM_TORGB_GAMMA)
        // Post-processing (TODO: All of these!).
        .value("LUX_FILM_UPDATEBLOOMLAYER", LUX_FILM_UPDATEBLOOMLAYER)
        .value("LUX_FILM_DELETEBLOOMLAYER", LUX_FILM_DELETEBLOOMLAYER)
        .value("LUX_FILM_BLOOMRADIUS", LUX_FILM_BLOOMRADIUS)
        .value("LUX_FILM_BLOOMWEIGHT", LUX_FILM_BLOOMWEIGHT)
        .value("LUX_FILM_UPDATEGLARELAYER", LUX_FILM_UPDATEGLARELAYER)
        .value("LUX_FILM_DELETEGLARELAYER", LUX_FILM_DELETEGLARELAYER)
        .value("LUX_FILM_GLARE_AMOUNT", LUX_FILM_GLARE_AMOUNT)
        .value("LUX_FILM_GLARE_RADIUS", LUX_FILM_GLARE_RADIUS)
        .value("LUX_FILM_GLARE_BLADES", LUX_FILM_GLARE_BLADES)
        .value("LUX_FILM_GLARE_THRESHOLD", LUX_FILM_GLARE_THRESHOLD)
        .value("LUX_FILM_BM3D_ENABLED", LUX_FILM_BM3D_ENABLED)
        .value("LUX_FILM_BM3D_STRENGTH", LUX_FILM_BM3D_STRENGTH)
        .value("LUX_FILM_VIGNETTING_ENABLED", LUX_FILM_VIGNETTING_ENABLED)
        .value("LUX_FILM_VIGNETTING_SCALE", LUX_FILM_VIGNETTING_SCALE)
        .value("LUX_FILM_ABERRATION_ENABLED", LUX_FILM_ABERRATION_ENABLED)
        .value("LUX_FILM_ABERRATION_AMOUNT", LUX_FILM_ABERRATION_AMOUNT)
        .value("LUX_FILM_NOISE_CHIU_ENABLED", LUX_FILM_NOISE_CHIU_ENABLED)
        .value("LUX_FILM_NOISE_CHIU_RADIUS", LUX_FILM_NOISE_CHIU_RADIUS)
        .value("LUX_FILM_NOISE_CHIU_INCLUDECENTER", LUX_FILM_NOISE_CHIU_INCLUDECENTER)
        .value("LUX_FILM_NOISE_GREYC_ENABLED", LUX_FILM_NOISE_GREYC_ENABLED)
        .value("LUX_FILM_NOISE_GREYC_AMPLITUDE", LUX_FILM_NOISE_GREYC_AMPLITUDE)
        .value("LUX_FILM_NOISE_GREYC_NBITER", LUX_FILM_NOISE_GREYC_NBITER)
        .value("LUX_FILM_NOISE_GREYC_SHARPNESS", LUX_FILM_NOISE_GREYC_SHARPNESS)
        .value("LUX_FILM_NOISE_GREYC_ANISOTROPY", LUX_FILM_NOISE_GREYC_ANISOTROPY)
        .value("LUX_FILM_NOISE_GREYC_ALPHA", LUX_FILM_NOISE_GREYC_ALPHA)
        .value("LUX_FILM_NOISE_GREYC_SIGMA", LUX_FILM_NOISE_GREYC_SIGMA)
        .value("LUX_FILM_NOISE_GREYC_FASTAPPROX", LUX_FILM_NOISE_GREYC_FASTAPPROX)
        .value("LUX_FILM_NOISE_GREYC_GAUSSPREC", LUX_FILM_NOISE_GREYC_GAUSSPREC)
        .value("LUX_FILM_NOISE_GREYC_DL", LUX_FILM_NOISE_GREYC_DL)
        .value("LUX_FILM_NOISE_GREYC_DA", LUX_FILM_NOISE_GREYC_DA)
        .value("LUX_FILM_NOISE_GREYC_INTERP", LUX_FILM_NOISE_GREYC_INTERP)
        .value("LUX_FILM_NOISE_GREYC_TILE", LUX_FILM_NOISE_GREYC_TILE)
        .value("LUX_FILM_NOISE_GREYC_BTILE", LUX_FILM_NOISE_GREYC_BTILE)
        .value("LUX_FILM_NOISE_GREYC_THREADS", LUX_FILM_NOISE_GREYC_THREADS)
        // Lightgroup control.
        .value("LUX_FILM_LG_COUNT", LUX_FILM_LG_COUNT)
        .value("LUX_FILM_LG_ENABLE", LUX_FILM_LG_ENABLE)
        .value("LUX_FILM_LG_NAME", LUX_FILM_LG_NAME)
        .value("LUX_FILM_LG_SCALE", LUX_FILM_LG_SCALE)
        .value("LUX_FILM_LG_SCALE_RED", LUX_FILM_LG_SCALE_RED)
        .value("LUX_FILM_LG_SCALE_BLUE", LUX_FILM_LG_SCALE_BLUE)
        .value("LUX_FILM_LG_SCALE_GREEN", LUX_FILM_LG_SCALE_GREEN)
        .value("LUX_FILM_LG_TEMPERATURE", LUX_FILM_LG_TEMPERATURE)
        .value("LUX_FILM_LG_SCALE_X", LUX_FILM_LG_SCALE_X)
        .value("LUX_FILM_LG_SCALE_Y", LUX_FILM_LG_SCALE_Y)
        .value("LUX_FILM_LG_SCALE_Z", LUX_FILM_LG_SCALE_Z);

    // Sub exporters.
    pylux::export_Context(m);
    pylux::export_Dynload(m);
    pylux::export_FlexImageFilm(m);
}
