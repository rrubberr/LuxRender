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

#ifndef LUX2_TEXTURE_H
#define LUX2_TEXTURE_H

#include "core/math/vecp.h"
#include "core/color/spectrum.h"
#include "core/color/color.h"
#include "core/bsdf.h"

#include <algorithm>
#include <array>
#include <optional>
#include <type_traits>

namespace lux2
{

    // ---------------------------------------------------------------------------
    // FresnelModel / FresnelGeneralP
    // ---------------------------------------------------------------------------

    // Fresnel evaluation model.
    enum class FresnelModel
    {
        Auto,
        Dielectric,
        Conductor,
        Full
    };

    // Complex IOR Fresnel data.
    struct FresnelGeneralP
    {
        FloatP eta; // real IOR
        FloatP k;   // imaginary IOR
        FresnelModel model;
    };

    // ---------------------------------------------------------------------------
    // ValueRange
    // ---------------------------------------------------------------------------

    // An interval [lo, hi] enclosing every value a texture can return.
    struct ValueRange
    {
        float lo, hi;
    };

    // The tightest [lo, hi] enclosing all four pairwise products.
    inline ValueRange RangeProduct(const ValueRange &a, const ValueRange &b)
    {
        const float p[4] = {a.lo * b.lo, a.lo * b.hi, a.hi * b.lo,
                            a.hi * b.hi};
        return ValueRange{*std::min_element(p, p + 4), *std::max_element(p, p + 4)};
    }

    // ---------------------------------------------------------------------------
    // Abstract texture interface
    // ---------------------------------------------------------------------------

    // Evaluated at a shading point.
    template <typename T>
    class Texture
    {
    public:
        virtual ~Texture() = default;

        // Evaluate at a packet of shading points.
        virtual T Evaluate(const DifferentialGeometryP &dg,
                           const SpectrumWavelengthsP &sw,
                           MaskP active = MaskP(true)) const = 0;

        // Height gradient in UV for bump mapping.
        virtual void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                            FloatP *dv) const
        {
            (void)dg;
            *du = FloatP(0.f);
            *dv = FloatP(0.f);
        }

        // Constant textures let the integrator skip eval.
        virtual bool IsConstant() const { return false; }

        // Representative CIE luminance Y in illuminant basis.
        virtual std::optional<float> IntegratedLuminance() const
        {
            return std::nullopt;
        }

        // Conservative scalar range of Evaluate output.
        virtual std::optional<ValueRange> Range() const { return std::nullopt; }
    };

    // ---------------------------------------------------------------------------
    // Texture type aliases
    // ---------------------------------------------------------------------------

    // Float texture.
    using FloatTexture = Texture<FloatP>;

   // Spectral color texture.
    using ColorTexture = Texture<FloatP>;

    // Fresnel texture.
    using FresnelTexture = Texture<FresnelGeneralP>;

    // ---------------------------------------------------------------------------
    // Constant texture
    // ---------------------------------------------------------------------------

    // A texture returning a single value for all points.
    template <typename T>
    class ConstantTexture : public Texture<T>
    {
    public:
        // Construct with a single value broadcast.
        explicit ConstantTexture(const T &value) : m_value(value) {}

        T Evaluate(const DifferentialGeometryP &, const SpectrumWavelengthsP &,
                   MaskP = MaskP(true)) const override
        {
            return m_value;
        }

        bool IsConstant() const override { return true; }

        // Degenerate range for the float/color case (T == FloatP).
        std::optional<ValueRange> Range() const override
        {
            if constexpr (std::is_same_v<T, FloatP>)
            {
                const float v = m_value[0];
                return ValueRange{v, v};
            }
            else
                return std::nullopt;
        }

    private:
        T m_value;
    };

    // ---------------------------------------------------------------------------
    // Constant color texture
    // ---------------------------------------------------------------------------

    // A constant RGB color reconstructed to a spectrum at each shading point.
    class ConstantColorTexture : public Texture<SWCSpectrumP>
    {
    public:
        explicit ConstantColorTexture(const RGBColorP &color,
                                      bool illuminant = false)
            : m_color(color), m_illuminant(illuminant)
        {
            Rebuild();
        }

        SWCSpectrumP Evaluate(const DifferentialGeometryP &,
                              const SpectrumWavelengthsP &sw,
                              MaskP = MaskP(true)) const override
        {
            // Spectrum table.
            const SWCSpectrumP r =
                SampleRegular1(m_tbl.data(), sw.binRGB, sw.offsetRGB);
            return m_illuminant ? ClampedLane(r) : r;
        }

        // Switch between the reflectant (E) and illuminant (D65) bases.
        void SetIlluminant()
        {
            m_illuminant = true;
            Rebuild();
        }

        bool IsConstant() const override { return true; }

        // Exact only in illuminant basis.
        std::optional<float> IntegratedLuminance() const override
        {
            if (!m_illuminant)
                return std::nullopt;
            return RGBIlluminanceY(RGBColor(m_color.r()[0], m_color.g()[0],
                                           m_color.b()[0]));
        }

        // min/max of the Smits table Evaluate samples from.
        std::optional<ValueRange> Range() const override
        {
            const auto [mn, mx] =
                std::minmax_element(m_tbl.begin(), m_tbl.end());
            return ValueRange{*mn, *mx};
        }

    private:
        void Rebuild()
        {
            BuildSmitsTable(m_color, m_illuminant, m_tbl.data());
        }

        RGBColorP m_color;
        bool m_illuminant;
        std::array<float, SMITS_BINS> m_tbl{};
    };

} // namespace lux2

#endif // LUX2_TEXTURE_H
