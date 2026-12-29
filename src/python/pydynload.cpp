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

#include "python/pydynload.h"

#include "core/dynload.h"

#include <map>
#include <string>

namespace pylux
{
namespace py = pybind11;
using lux2::DynamicLoader;

// Collect the keys of a plugin registry into a Python list.
template <class CreateFn>
static py::list
registered_names(const std::map<std::string, CreateFn> &m)
{
    py::list names;
    for (const auto &kv : m)
        names.append(kv.first);
    return names;
}

#define PYLUX_REGISTERED(fn_name, accessor)                                    \
    m.def(                                                                     \
        #fn_name, []() { return registered_names(accessor); },                 \
        "List registered " #accessor " plugin names.");

void
export_Dynload(py::module_ &m)
{
    PYLUX_REGISTERED(getRegisteredShapes, DynamicLoader::registeredShapes())
    PYLUX_REGISTERED(getRegisteredMaterials,
                     DynamicLoader::registeredMaterials())
    PYLUX_REGISTERED(getRegisteredMediums, DynamicLoader::registeredMediums())
    PYLUX_REGISTERED(getRegisteredLights, DynamicLoader::registeredLights())
    PYLUX_REGISTERED(getRegisteredFloatTextures,
                     DynamicLoader::registeredFloatTextures())
    PYLUX_REGISTERED(getRegisteredColorTextures,
                     DynamicLoader::registeredColorTextures())
    PYLUX_REGISTERED(getRegisteredFresnelTextures,
                     DynamicLoader::registeredFresnelTextures())
    PYLUX_REGISTERED(getRegisteredCameras, DynamicLoader::registeredCameras())
    PYLUX_REGISTERED(getRegisteredSamplers, DynamicLoader::registeredSamplers())
    PYLUX_REGISTERED(getRegisteredPixelSamplers,
                     DynamicLoader::registeredPixelSamplers())
    PYLUX_REGISTERED(getRegisteredFilters, DynamicLoader::registeredFilters())
    PYLUX_REGISTERED(getRegisteredFilms, DynamicLoader::registeredFilms())
    PYLUX_REGISTERED(getRegisteredSurfaceIntegrators,
                     DynamicLoader::registeredSurfaceIntegrators())
    PYLUX_REGISTERED(getRegisteredVolumeIntegrators,
                     DynamicLoader::registeredVolumeIntegrators())
    PYLUX_REGISTERED(getRegisteredRenderers,
                     DynamicLoader::registeredRenderers())
}

#undef PYLUX_REGISTERED

} // namespace pylux
