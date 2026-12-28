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

// Densitygrid is a 3D scalar grid over a unit box, used as a volume
// coefficient source.

#include "textures/densitygrid.h"

#include "core/dynload.h"
#include "core/error.h"
#include "core/paramset.h"
#include "core/register.h"
#include "core/texture.h"
#include "core/texture_mapping.h"
#include "core/volumefield.h"

#include <cstdint>
#include <memory>
#include <string>

namespace lux2
{
    class DensityGridTexture : public Texture<FloatP>
    {
    public:
        DensityGridTexture(GridField grid, TextureMapping3D map)
            : m_grid(std::move(grid)), m_map(std::move(map))
        {
        }

        FloatP Evaluate(const DifferentialGeometryP &dg,
                        const SpectrumWavelengthsP &,
                        MaskP active = MaskP(true)) const override
        {
            // The grid extent is the unit box; Map yields [0,1] relative
            // coordinates.
            return m_grid.Eval(m_map.Map(dg, active), active);
        }

        // Grid min/max, widened to include the outside value for black/white wrap.
        std::optional<ValueRange> Range() const override
        {
            const std::vector<float> &d = m_grid.Data();
            if (d.empty())
                return ValueRange{0.f, 0.f};
            float lo = d[0], hi = d[0];
            for (float v : d)
            {
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
            const GridField::WrapMode w = m_grid.Wrap();
            if (w == GridField::WRAP_BLACK)
                lo = std::min(lo, 0.f);
            else if (w == GridField::WRAP_WHITE)
                hi = std::max(hi, 1.f);
            return ValueRange{lo, hi};
        }

        // Accessors for a volume consumer building a majorant grid.
        const GridField &Grid() const { return m_grid; }
        const TextureMapping3D &Map() const { return m_map; }

        static std::shared_ptr<FloatTexture> CreateFloatTexture(
            const PluginContext &ctx);

    private:
        GridField m_grid;
        TextureMapping3D m_map;
    };

    // If `tex` is a densitygrid, expose its field and world->texture transform.
    bool GetDensityGrid(const std::shared_ptr<Texture<FloatP>> &tex,
                        const GridField **outGrid, const Transform **outW2T)
    {
        auto *d = dynamic_cast<DensityGridTexture *>(tex.get());
        if (!d)
            return false;
        const Transform *w2t = d->Map().WorldToTextureOrNull();
        if (!w2t)
            return false;
        *outGrid = &d->Grid();
        *outW2T = w2t;
        return true;
    }

    std::shared_ptr<FloatTexture> DensityGridTexture::CreateFloatTexture(
        const PluginContext &ctx)
    {
        const ParamSet &tp = ctx.Params();
        std::uint32_t n = 0;
        const float *data = tp.FindFloat("density", &n);
        const int nx = tp.FindOneInt("nx", 1), ny = tp.FindOneInt("ny", 1),
                  nz = tp.FindOneInt("nz", 1);
        if (!data || nx <= 0 || ny <= 0 || nz <= 0 ||
            std::uint64_t(n) != std::uint64_t(nx) * ny * nz)
        {
            LOG(LUX_ERROR, LUX_CONSISTENCY)
                << "densitygrid: got " << n << " density values but nx*ny*nz = "
                << nx * ny * nz;
            return nullptr;
        }

        const std::string w = tp.FindOneString("wrap", "repeat");
        const auto wrap = w == "clamp"    ? GridField::WRAP_CLAMP
                          : w == "black"  ? GridField::WRAP_BLACK
                          : w == "white"  ? GridField::WRAP_WHITE
                                          : GridField::WRAP_REPEAT;

        // ctx.transform is the texture's tex2world.
        const auto map =
            TextureMapping3D::FromParams(ctx.transform, tp, ctx.geomXforms);
        return std::make_shared<DensityGridTexture>(
            GridField(nx, ny, nz, data, BBox(Point3f(0.f), Point3f(1.f)), wrap),
            map);
    }

    LUX2_REGISTER_FLOAT_TEXTURE(DensityGridTexture, "densitygrid");

} // namespace lux2
