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

// Tile context shared by all integrators.

#ifndef LUX2_INTEGRATORS_LANE_TILE_CTX_H
#define LUX2_INTEGRATORS_LANE_TILE_CTX_H

#include "integrators/wavefront/lane/keys.h"
#include "integrators/wavefront/lane/occlusion.h"

#include "core/math/vecp.h"
#include "core/renderinghints.h"

#include <enoki/array.h>

#include <cstdint>
#include <string>
#include <vector>

namespace lux2
{
    class BsdfPtrTable;
    class Camera;
    class EmbreeScene;
    class Light;
    class MediumPtrTable;
    class Scene;

    // What Build() needs beyond the scene.
    struct TileCtxOptions
    {
        // Tables built at Start() and indexed by group.
        const std::vector<LightsSamplingStrategy> *prebuiltD = nullptr;
        const std::vector<LightsSamplingStrategy> *prebuiltP = nullptr;
    };

    // Immutable after Build(). Not copyable.
    struct TileCtx
    {
        TileCtx() = default;
        TileCtx(const TileCtx &) = delete;
        TileCtx &operator=(const TileCtx &) = delete;

        const EmbreeScene *embree = nullptr;
        const BsdfPtrTable *table = nullptr;
        const MediumPtrTable *mediumTable = nullptr;
        bool hasMedia = false;
        // Occlusion inputs.
        ShadowCtx shadow;

        // Active lightgroup filtering.
        int activeGroup = 0;
        bool multiGroup = false;

        // Lights of the active group, indexed by light id within the group.
        std::vector<const Light *> lightPtrs;
        std::vector<float> lightInf;
        // Medium enclosing each light's emission point.
        std::vector<std::uint32_t> lightMedium;
        int nLights = 0;

        // Area lights by area id, and by lightPtrs.
        std::vector<const Light *> areaPtrs;
        std::vector<std::int32_t> areaGroup;
        std::vector<float> areaByLightId;
        std::vector<float> areaByLightIdx;
        // Origin kind per lightPtrs index.
        std::vector<float> originKindByIdx;

        // Sampling tables for the active group.
        const LightsSamplingStrategy *lsD = nullptr;
        const LightsSamplingStrategy *lsP = nullptr;

      private:
        friend void BuildTileCtx(const Scene &, const TileCtxOptions &, TileCtx &);
    };

    // Fill everything derivable from the scene.
    void BuildTileCtx(const Scene &scene, const TileCtxOptions &opts, TileCtx &out);

    // Positional delta light (point/spot) at a lightPtrs index.
    inline MaskP IsDeltaLight(const TileCtx &c, const UInt32P &lightIdx,
                              const MaskP &active)
    {
        return enoki::gather<FloatP>(c.originKindByIdx.data(), lightIdx, active) >
               FloatP(0.5f);
    }

    // Area lights whose group matches the active group.
    inline MaskP InActiveAreaGroup(const TileCtx &c, const UInt32P &lightID,
                                   const MaskP &active)
    {
        if (!c.multiGroup)
            return active;
        const Int32P g =
            enoki::gather<Int32P>(c.areaGroup.data(), lightID, active);
        return active && eq(g, Int32P(c.activeGroup));
    }

} // namespace lux2

#endif // LUX2_INTEGRATORS_LANE_TILE_CTX_H
